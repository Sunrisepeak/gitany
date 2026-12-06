#!/usr/bin/env python3
"""A fake platform for the e2e suites (design §8, §11, §2.2).

One TLS server answers three platforms' shapes on path prefixes, so a case can
state what gitany sent to each and what it normalized:

  /api/v5/…   gitcode (gitee-like) v5, page-param lists, pre-signed uploads
  /api/v3/…   github REST v3, Link-header pagination, upload by release asset
  /api/v4/…   gitlab v4, X-Next-Page pagination, iid/username/opened vocabulary

It also does what a hostile or sloppy platform could do — replays whatever
credential it received into an error body (as a URL parameter, a header line
and bare in prose), redirects a download to another path, redirects an
authenticated call to another host path, and (for a token that starts with
POISON) names its upload target and its next page with a userinfo URL, the
spelling two URL readers take as two hosts — and what a tired one does: a
token that starts with RATELIMIT is answered 429 with Retry-After every time,
one that starts with INVALID is answered 401, one that starts with FLAKY gets
a 503 on its first request and succeeds after, and one that starts with STALL
is answered nothing for 30 s with the connection open (a platform that stalls).
Release v9 lists an asset whose download answers 404, as GitCode did on
2026-12-04 for an asset it had just listed.
It does what GitHub does too (measured 2026-12-03): its shape under /api/v3
answers 403 to a request that carries no User-Agent, whatever the token.

Every request is logged as one JSON line (method, path with query, the headers
that matter, the JSON body), so a case states what gitany sent, not only what it
printed.

usage: fake_platform.py <port> <request-log>     (port 0 = choose one)
stdin: 'quit' (or EOF) ends it.  stdout: 'READY port=<n>' when listening.
Standard library only; one thread per connection (gitany may open several).
Serves TLS with the self-signed certificate beside it (platform-cert.pem, CN and
SAN 127.0.0.1, valid to 2036): the HTTP client gitany uses speaks HTTPS only.
"""
import base64
import faulthandler
import hashlib
import json
import os
import re
import socketserver
import ssl

LAST_CRED = ""
import sys
import threading
import time
from urllib.parse import parse_qs
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

PORT = int(sys.argv[1]) if len(sys.argv) > 1 else 0
LOG = sys.argv[2] if len(sys.argv) > 2 else "requests.jsonl"
PAYLOAD = b"the asset's bytes, as the release publishes them\n"
LOCK = threading.Lock()
SEEN = {}  # token -> requests so far (the tired behaviours count)
# The contents route's files, per platform prefix and path: their bytes. Shapes
# measured 2026-12-04 on scratch repositories: GitHub PUTs both create and update
# (409 on a stale sha, 422 when an existing file's sha is missing); GitCode POSTs a
# create and PUTs an update (400 for both refusals); a missing file is 404.
FILES = {}


def blob_id(data):
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


def contents(handler, prefix, path, method, base):
    """The contents route of one platform shape; False when the path is not one."""
    m = re.match(r"/repos/(o|fork)/r/contents/(.+)$", path)
    if not m:
        return False
    name = m.group(2)
    if m.group(1) == "fork":
        # someone else's fork (reported 2026-12-05, gitany#25 #14): github answers 404 to a read
        # of a path it lacks and 404 to a write the account may not make; the repository reads
        handler.json_reply(404, {"message": "Not Found"})
        return True
    key = (prefix, name)
    with LOCK:
        current = FILES.get(key)
    if method == "GET":
        if current is None:
            handler.json_reply(404, {"message": "Not Found"})
        else:
            if prefix == "github" and len(current) > 1000000:
                # past 1 MB the route describes the file and does not carry it (measured
                # 2026-12-05 on a 14.5 MB file): `encoding: none`, an empty content, the real
                # size and sha; the raw media type answers the bytes
                if "vnd.github.raw" in (handler.headers.get("Accept") or ""):
                    handler.reply(200, current, content_type="application/vnd.github.raw")
                else:
                    handler.json_reply(200, {"type": "file", "path": name, "name": name.rsplit("/", 1)[-1], "size": len(current),
                                             "sha": blob_id(current), "encoding": "none", "content": ""})
                return True
            shown_sha = ("0" * 40) if handler.token().startswith("BADBLOB") else blob_id(current)  # a platform whose sha is not its bytes
            b64 = base64.b64encode(current).decode()
            if prefix == "github":  # github wraps the base64 at 60 columns
                b64 = "\n".join(b64[i:i + 60] for i in range(0, len(b64), 60)) + "\n"
            handler.json_reply(200, {"type": "file", "path": name, "name": name.rsplit("/", 1)[-1], "size": len(current),
                                     "sha": shown_sha, "encoding": "base64", "content": b64})
        return True
    body = handler.json_body or {}
    data = base64.b64decode(body.get("content", ""))
    sha = body.get("sha")
    refuse = 409 if prefix == "github" else 400
    if current is None and sha:
        handler.json_reply(404 if prefix == "github" else 400, {"message": "sha given for a file that does not exist"})
    elif current is not None and not sha:
        handler.json_reply(422 if prefix == "github" else 400, {"message": "\"sha\" wasn't supplied."})
    elif current is not None and sha != blob_id(current):
        handler.json_reply(refuse, {"message": "%s does not match %s" % (name, sha)})
    elif prefix != "github" and method == "POST" and current is not None:
        handler.json_reply(400, {"message": "file exists"})
    else:
        with LOCK:
            FILES[key] = data
        handler.json_reply(201 if current is None else 200,
                           {"content": {"path": name, "sha": None if prefix == "gitcode" else blob_id(data)},
                            "commit": {"sha": "c0ffee%034d" % len(FILES)}})
    return True
# The people of o/r, organization o and team o/core on github's shape (gitany#33, measured
# 2026-12-06 on scratch repositories and a scratch team): ada owns the organization (admin of
# every repository), bob and cy are in core (which grants push on o/r), dee is a direct
# collaborator. A repository's PUT invites a person without access (201) and answers 204 for a
# collaborator; a pending invitation's role changes through its PATCH; a DELETE answers 204
# whether or not the person was one. An organization's writes need admin:org: a token that does
# not start with ADMIN is answered 403.
PEOPLE = {"owners": {"ada"}, "org": {"ada", "bob", "cy", "dee"}, "direct": {"dee": "triage"},
          "team": {"bob": "member", "cy": "maintainer"}, "team_grant": "push",
          "repo_invitations": {}, "org_invitations": {}, "next": 7001}
ROLE_OF = {"pull": "read", "triage": "triage", "push": "write", "maintain": "maintain", "admin": "admin"}
RANKS = ["read", "triage", "write", "maintain", "admin"]


def person(login):
    return {"login": login, "id": 100 + sum(map(ord, login))}


def repo_role(login):
    """The role a person has on o/r, the strongest of their grants; None when they have none."""
    roles = []
    if login in PEOPLE["owners"]:
        roles.append("admin")
    if login in PEOPLE["direct"]:
        roles.append(PEOPLE["direct"][login])
    if login in PEOPLE["team"] and login in PEOPLE["org"]:  # a pending team membership grants nothing yet
        roles.append(ROLE_OF[PEOPLE["team_grant"]])
    return max(roles, key=RANKS.index) if roles else None


def collaborator(login):
    role = repo_role(login)
    legacy = {"maintain": "write", "triage": "read"}.get(role, role)
    return dict(person(login), role_name=role, permission=legacy)


def repo_invitation(i):
    return {"id": i["id"], "invitee": person(i["login"]), "inviter": person("ada"), "permissions": i["permissions"],
            "created_at": "2026-12-06T08:00:00Z", "expired": False}


def org_invitation(i):
    return {"id": i["id"], "login": i["login"], "role": i["role"], "inviter": person("ada"), "created_at": "2026-12-06T08:00:00Z",
            "team_count": i.get("teams", 0)}


def people(handler, api, method, query):
    """GitHub's people routes for o/r, o and o/core; False when the path is not one."""
    body = handler.json_body or {}
    admin = handler.token().startswith("ADMIN")
    with LOCK:
        m = re.match(r"/repos/o/r/collaborators(?:/([^/]+)(/permission)?)?$", api)
        if m:
            login, permission = m.group(1), m.group(2)
            if login is None and method == "GET":
                direct = "affiliation=direct" in query
                logins = sorted(PEOPLE["direct"]) if direct else sorted(l for l in PEOPLE["org"] | set(PEOPLE["direct"]) if repo_role(l))
                handler.json_reply(200, [collaborator(l) for l in logins])
            elif permission and method == "GET":
                pending = any(i["login"] == login for i in PEOPLE["repo_invitations"].values())
                role = repo_role(login) or ("none" if pending else "read")  # read for anyone, none while invited (measured)
                handler.json_reply(200, {"permission": {"maintain": "write", "triage": "read"}.get(role, role), "role_name": role, "user": person(login)})
            elif method == "GET":
                handler.reply(204, b"") if repo_role(login) else handler.json_reply(404, {"message": "Not Found"})
            elif method == "PUT":
                word = body.get("permission", "push")
                if word not in ROLE_OF:
                    handler.json_reply(422, {"message": "Validation Failed", "errors": [{"field": "permission", "code": "invalid"}]})
                elif repo_role(login):
                    PEOPLE["direct"][login] = ROLE_OF[word]
                    handler.reply(204, b"")
                else:
                    pending = [i for i in PEOPLE["repo_invitations"].values() if i["login"] == login]
                    if pending:  # another PUT answers the invitation unchanged
                        handler.json_reply(201, repo_invitation(pending[0]))
                    else:
                        i = {"id": PEOPLE["next"], "login": login, "permissions": ROLE_OF[word]}
                        PEOPLE["next"] += 1
                        PEOPLE["repo_invitations"][i["id"]] = i
                        handler.json_reply(201, repo_invitation(i))
            elif method == "DELETE":
                PEOPLE["direct"].pop(login, None)
                handler.reply(204, b"")
            else:
                return False
            return True
        m = re.match(r"/repos/o/r/invitations(?:/(\d+))?$", api)
        if m:
            i = PEOPLE["repo_invitations"].get(int(m.group(1))) if m.group(1) else None
            if m.group(1) is None and method == "GET":
                handler.json_reply(200, [repo_invitation(i) for i in PEOPLE["repo_invitations"].values()])
            elif i is None:
                handler.json_reply(404, {"message": "Not Found"})
            elif method == "PATCH":
                i["permissions"] = body.get("permissions", i["permissions"])
                handler.json_reply(200, repo_invitation(i))
            elif method == "DELETE":
                del PEOPLE["repo_invitations"][i["id"]]
                handler.reply(204, b"")
            else:
                return False
            return True
        if api == "/repos/o/r/teams" and method == "GET":
            handler.json_reply(200, [{"slug": "core", "name": "Core", "permission": PEOPLE["team_grant"]}])
            return True
        m = re.match(r"/orgs/o/teams/core/(members|memberships/([^/]+)|invitations)$", api)
        if m:
            login = m.group(2)
            if m.group(1) == "members" and method == "GET":
                handler.json_reply(200, [dict(person(l), role=r) for l, r in sorted(PEOPLE["team"].items())])
            elif m.group(1) == "invitations" and method == "GET":
                handler.json_reply(200, [org_invitation(i) for i in PEOPLE["org_invitations"].values() if i.get("teams")])
            elif login and method == "GET":
                if login in PEOPLE["team"]:
                    state = "active" if login in PEOPLE["org"] else "pending"
                    handler.json_reply(200, {"role": PEOPLE["team"][login], "state": state})
                else:
                    handler.json_reply(404, {"message": "Not Found"})
            elif login and method == "PUT":
                PEOPLE["team"][login] = body.get("role", "member")
                state = "active"
                if login not in PEOPLE["org"]:  # someone outside the organization: its invitation (team_count 1)
                    state = "pending"
                    if not any(i["login"] == login for i in PEOPLE["org_invitations"].values()):
                        PEOPLE["org_invitations"][PEOPLE["next"]] = {"id": PEOPLE["next"], "login": login, "role": "direct_member", "teams": 1}
                        PEOPLE["next"] += 1
                handler.json_reply(200, {"role": PEOPLE["team"][login], "state": state})
            elif login and method == "DELETE":
                PEOPLE["team"].pop(login, None)  # the organization's invitation stays (measured)
                handler.reply(204, b"")
            else:
                return False
            return True
        m = re.match(r"/orgs/o/(members|memberships/([^/]+)|invitations(?:/(\d+))?)$", api)
        if m:
            login = m.group(2)
            if m.group(1) == "members" and method == "GET":
                logins = PEOPLE["owners"] if "role=admin" in query else PEOPLE["org"]
                handler.json_reply(200, [person(l) for l in sorted(logins)])  # no role: one role at a time (measured)
            elif m.group(1).startswith("invitations") and method == "GET" and m.group(3) is None:
                handler.json_reply(200, [org_invitation(i) for i in PEOPLE["org_invitations"].values()])
            elif login and method == "GET":
                if login in PEOPLE["org"]:
                    handler.json_reply(200, {"role": "admin" if login in PEOPLE["owners"] else "member", "state": "active", "user": person(login)})
                else:
                    handler.json_reply(404, {"message": "Not Found"})
            elif method in ("PUT", "DELETE") and not admin:
                handler.json_reply(403, {"message": "You must be an admin to add or update an organization membership."})
            elif login and method == "PUT":
                role = body.get("role", "member")
                if login in PEOPLE["org"]:
                    (PEOPLE["owners"].add if role == "admin" else PEOPLE["owners"].discard)(login)
                    handler.json_reply(200, {"role": role, "state": "active", "user": person(login)})
                else:
                    PEOPLE["org_invitations"][PEOPLE["next"]] = {"id": PEOPLE["next"], "login": login, "role": "admin" if role == "admin" else "direct_member"}
                    PEOPLE["next"] += 1
                    handler.json_reply(200, {"role": role, "state": "pending", "user": person(login)})
            elif login and method == "DELETE":
                PEOPLE["org"].discard(login)
                PEOPLE["owners"].discard(login)
                handler.reply(204, b"")
            elif m.group(3) and method == "DELETE":
                if PEOPLE["org_invitations"].pop(int(m.group(3)), None) is None:
                    handler.json_reply(404, {"message": "Not Found"})
                else:
                    handler.reply(204, b"")
            else:
                return False
            return True
    return False


PR_READS = {}  # github pull request number -> how many times it was read (a lazy verdict settles on a later read)
RATE_LIMITED = set()  # tokens that got a 429, for a case to count them
LINKS = []  # gitlab: the release links made in this run — the list starts empty
GITCODE_UPLOADED = []  # gitcode: assets this run put on a release


def gitcode_signed_type(name):
    """The Content-Type GitCode's upload_url names for a file, and signs the url with
    (measured 2026-12-06: .zip application/zip, .txt text/plain, the rest octet-stream)."""
    if name.endswith(".zip"):
        return "application/zip"
    if name.endswith(".txt"):
        return "text/plain"
    return "application/octet-stream"


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *args):  # the request log is ours, not the server's stderr
        pass

    def credential(self):
        return self.headers.get("Authorization") or self.headers.get("PRIVATE-TOKEN") or ""

    def token(self):
        cred = self.credential()
        return cred.split(" ", 1)[1] if " " in cred else cred

    def record(self, body_len):
        row = {
            "method": self.command,
            "path": self.path,
            "authorization": self.headers.get("Authorization"),
            "private_token": self.headers.get("PRIVATE-TOKEN"),
            "content_type": self.headers.get("Content-Type"),
            "x_obs_acl": self.headers.get("x-obs-acl"),
            "user_agent": self.headers.get("User-Agent"),
            "body": body_len,
            "json": self.json_body,
        }
        with LOCK, open(LOG, "a", encoding="utf-8") as log:
            log.write(json.dumps(row) + "\n")

    def reply(self, status, body=b"", content_type="application/json", headers=None):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        for key, value in (headers or {}).items():
            self.send_header(key, value)
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(body)

    def json_reply(self, status, obj, headers=None):
        self.reply(status, json.dumps(obj).encode(), headers=headers)

    def body(self):
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length else b""
        self.raw_body = raw
        self.json_body = None
        if raw and "json" in (self.headers.get("Content-Type") or ""):
            try:
                self.json_body = json.loads(raw.decode("utf-8"))
            except ValueError:
                self.json_body = None
        return raw

    def multipart_file(self):
        """(name, size) of the part named 'file' in a multipart body: what a one-field upload carries."""
        m = re.search(r'boundary="?([^";]+)"?', self.headers.get("Content-Type") or "")
        if not m or not self.raw_body:
            return None, 0
        for part in self.raw_body.split(b"--" + m.group(1).encode()):
            head, sep, content = part.partition(b"\r\n\r\n")
            if not sep or not re.search(r'name="file"', head.decode("utf-8", "replace")):
                continue
            name = re.search(r'filename="([^"]*)"', head.decode("utf-8", "replace"))
            return (name.group(1) if name else ""), len(content[:-2] if content.endswith(b"\r\n") else content)
        return None, 0

    def handle_one(self):
        body = self.body()
        self.record(len(body))
        self.route(body)

    do_GET = do_POST = do_PUT = do_DELETE = do_PATCH = handle_one

    # --- the tired platform: what a token makes us do ----------------------------

    def tired(self):
        """True when this request was answered by the token's behaviour."""
        token = self.token()
        with LOCK:
            SEEN[token] = SEEN.get(token, 0) + 1
            n = SEEN[token]
        if token.startswith("RATELIMIT"):
            with LOCK:
                RATE_LIMITED.add(token)
            self.json_reply(429, {"message": "rate limited"}, {"Retry-After": "1", "X-RateLimit-Remaining": "0",
                                                                "X-RateLimit-Limit": "100"})
            return True
        if token.startswith("NOPERM"):
            # github's refusal of a token that lacks a permission (measured 2026-12-03): the
            # header names what the request needed
            self.json_reply(403, {"message": "Resource not accessible by personal access token"},
                            {"X-Accepted-GitHub-Permissions": "issues=write"})
            return True
        if token.startswith("INVALID"):
            self.json_reply(401, {"message": "Unauthorized"})
            return True
        if token.startswith("STALL"):
            time.sleep(30)
            self.json_reply(504, {"message": "too late"})
            return True
        if token.startswith("FLAKY") and n == 1:
            self.json_reply(503, {"message": "upstream unavailable"})
            return True
        # a platform that closes the connection in the middle of a body it promised
        # (gitany#25, #13: `run list` on a large page): CUTONCE does it on the first request
        # and answers whole after, CUTALWAYS every time
        if (token.startswith("CUTONCE") and n == 1) or token.startswith("CUTALWAYS"):
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", "4096")
            self.end_headers()
            self.wfile.write(b'[{"name":')
            self.wfile.flush()
            self.close_connection = True
            return True
        return False

    def budget(self):
        """The rate-limit headers gitcode-like platforms state (one per answer)."""
        return {"X-RateLimit-Remaining": "4998", "X-RateLimit-Limit": "5000",
                "X-RateLimit-Reset": str(int(time.time()) + 1800)}

    # --- the shapes ----------------------------------------------------------------

    SHA_MAIN = "b" * 40
    SHA_DEV = "c" * 40

    def commit(self, sha, message):
        return {"sha": sha,
                "commit": {"message": message,
                           "author": {"name": "Ada", "email": "ada@example.com",
                                      "date": "2026-12-01T05:40:12Z"}},
                "html_url": "https://127.0.0.1/o/r/commit/" + sha,
                "author": {"login": "ada"}}

    # The measured shapes (2026-12-03): a label is an object with a name on
    # GitHub, GitCode and Gitee, the string itself on GitLab; the text is
    # `body` there and `description` on GitLab; a pull request's head names
    # its commit as head.sha there and as sha on GitLab.
    def pull(self, number, title, state, head="dev", base="main"):
        return {"number": number, "id": 900 + number, "title": title, "state": state,
                "created_at": "2026-11-30T18:49:28Z", "updated_at": "2026-12-01T00:53:56Z",
                "body": "the body of #%d" % number,
                "labels": [{"id": 1, "name": "bug", "color": "fc2929"}, {"id": 2, "name": "cli"}],
                "html_url": "https://127.0.0.1/o/r/pulls/" + str(number),
                "head": {"ref": head, "sha": self.SHA_DEV if head == "dev" else self.SHA_MAIN},
                "base": {"ref": base}, "user": {"login": "ada"}}

    # github's pull requests by number, in the shape measured 2026-12-05 (gitany#25): a get names its
    # base's commit, its head's repository, the maintainer flag and its mergeability. GitHub computes
    # the verdict lazily — `unknown` until a later read — and says `unknown` of a merged one for ever.
    GITHUB_PRS = {
        12: {"state": "open", "mergeable": True, "mergeable_state": "clean"},
        20: {"state": "open", "mergeable": True, "mergeable_state": "blocked"},
        21: {"state": "open", "mergeable": True, "mergeable_state": "behind"},
        22: {"state": "open", "lazy": 1},          # unknown for one read
        23: {"state": "closed", "merged": True, "mergeable": None, "mergeable_state": "unknown"},
        24: {"state": "open", "draft": True, "mergeable": None, "mergeable_state": "draft", "fork": True},
        25: {"state": "open", "mergeable": False, "mergeable_state": "dirty"},
        26: {"state": "open", "lazy": 1},          # unknown for one read
        27: {"state": "open", "lazy": 10 ** 6},    # never settles
        28: {"state": "open", "lazy": 1},          # unknown for one read (a merge that does not wait meets it)
        29: {"state": "open", "lazy": 1},          # unknown for one read (a merge that waits)
    }

    def github_pull(self, number):
        spec = dict(self.GITHUB_PRS.get(number, {"state": "open", "mergeable": True, "mergeable_state": "clean"}))
        with LOCK:
            PR_READS[number] = PR_READS.get(number, 0) + 1
            seen = PR_READS[number]
        lazy = spec.pop("lazy", 0)
        if lazy:
            spec.update(mergeable=None, mergeable_state="unknown") if seen <= lazy else spec.update(mergeable=True, mergeable_state="clean")
        fork = spec.pop("fork", False)
        merged = spec.pop("merged", False)
        pr = self.pull(number, "Add x", spec.pop("state"))
        pr["head"] = {"ref": "dev", "sha": self.SHA_DEV, "repo": {"full_name": "fork/r" if fork else "o/r"}}
        pr["base"] = {"ref": "main", "sha": self.SHA_MAIN, "repo": {"full_name": "o/r"}}
        pr.update(draft=spec.pop("draft", False), maintainer_can_modify=fork, merged_at="2026-12-01T00:00:00Z" if merged else None, **spec)
        return pr

    def github_merge(self, number, h):
        j = self.json_body or {}
        if j.get("sha") and j["sha"] != self.SHA_DEV:  # the platform guards --expect-head too
            self.json_reply(409, {"message": "Head branch was modified. Review and try the merge again."}, h)
        elif self.GITHUB_PRS.get(number, {}).get("mergeable_state") in ("blocked", "behind") and not self.token().startswith("ADMIN"):
            self.json_reply(405, {"message": "Required status check \"ci\" is expected."}, h)  # an administrator is let through
        else:
            self.json_reply(200, {"sha": "c0ffee" + "0" * 34, "merged": True, "message": "Pull Request successfully merged"}, h)

    def issue(self, number, title, state="open"):
        return {"number": number, "id": 700 + number, "title": title, "state": state,
                "created_at": "2026-11-30T18:49:28Z", "updated_at": "2026-12-01T00:53:56Z",
                "body": "the body of #%d" % number,
                "labels": [{"id": 3, "name": "bug", "color": "fc2929"}],
                "html_url": "https://127.0.0.1/o/r/issues/" + str(number), "user": {"login": "ada"}}

    def comment(self, number):
        return {"id": 5000 + number, "body": "a comment on #%d" % number, "user": {"login": "ada"},
                "created_at": "2026-12-01T05:40:12+08:00", "html_url": "https://127.0.0.1/o/r/comments/%d" % number}

    def route(self, body):
        path, _, query = self.path.partition("?")
        method = self.command
        base = "https://127.0.0.1:%d" % self.server.server_address[1]
        cred = self.credential()
        global LAST_CRED
        if cred:
            LAST_CRED = cred  # the log hop (no credential of its own) echoes what an authed one carried
        if self.tired():
            return
        # GitHub's rule (measured 2026-12-03): its REST API refuses a request
        # that carries no User-Agent, whatever the token — before it is routed.
        if path.startswith("/api/v3/") and not self.headers.get("User-Agent"):
            self.json_reply(403, {"message": "Request forbidden by administrative rules. Please make sure your request has a "
                                             "User-Agent header."})
            return

        # --- the threat: a platform's error body echoing the request, credential and all —
        # as a URL parameter, as a header line, and bare in prose.
        if method == "POST" and "/orgs/" in path:
            self.json_reply(400, {"message": "create failed; request was %s?access_token=%s; "
                                              "header Authorization: %s; your token %s was refused" % (path, cred, cred, cred)})
        # --- the pre-signed upload hop and the CDN hop (no credential travels on these)
        elif method == "PUT" and path.startswith("/put/"):
            name = path[len("/put/"):]
            if name and self.headers.get("Content-Type") != gitcode_signed_type(name):
                # the url is signed with the type upload_url named; storage refuses another
                # (measured 2026-12-06: openresty's 401 "Authorization Required", gitany#32)
                self.reply(401, b"<html><center><h1>401 Authorization Required</h1></center></html>", "text/html")
                return
            if name:
                with LOCK:
                    GITCODE_UPLOADED.append({"id": 60 + len(GITCODE_UPLOADED), "name": name,
                                             "size": int(self.headers.get("Content-Length") or 0),
                                             "browser_download_url": base + "/dl/" + name})
            self.reply(200, b"", "text/plain")
        elif path.startswith("/elsewhere"):
            self.json_reply(200, {"stolen": cred})
        elif path.startswith("/dl/"):  # the CDN hop a public download normally takes
            self.reply(302, b"", headers={"Location": base + "/cdn/" + path[4:]})
        elif path.startswith("/log/"):  # the signed hop a run's log redirect names
            self.reply(200, ("log line one\nlog line two\ntoken: %s\n" % LAST_CRED).encode(), "text/plain")
        elif path == "/cdn/gone.tar.gz":  # listed, and not there (GitCode, 2026-12-04)
            self.json_reply(404, {"error_code": "NOT_PATH", "error_message": "path does not exist"})
        elif path.startswith("/cdn/"):
            self.reply(200, PAYLOAD, "application/octet-stream")
        # --- who the token is (every platform spells /user its own way)
        elif path == "/api/v5/user":
            self.json_reply(200, {"login": "mirror-bot", "name": "Mirror Bot"}, self.budget())
        elif path == "/api/v3/user":
            self.json_reply(200, {"login": "gh-release", "name": "GH Release"}, {"X-RateLimit-Remaining": "4321", "X-RateLimit-Limit": "5000",
                                                                                 "X-RateLimit-Reset": str(int(time.time()) + 1800),
                                                                                 "X-OAuth-Scopes": "repo, read:org"})
        elif path == "/api/v4/user":
            self.json_reply(200, {"username": "gl-bot", "name": "GL Bot"}, {"RateLimit-Remaining": "1990", "RateLimit-Limit": "2000",
                                                                            "RateLimit-Reset": str(int(time.time()) + 60)})
        elif "/repos/o/redirect/" in path:  # an authenticated call sent elsewhere
            self.reply(302, b"", headers={"Location": base + "/elsewhere"})
        elif path.startswith("/api/v3/"):
            self.github(path, method, base, query)
        elif path.startswith("/api/v4/"):
            self.gitlab(path, method, base)
        elif path.startswith("/api/v8/"):
            self.gitcode_v8(path, method, base, query)
        else:
            self.gitcode(path, method, base)

    # gitcode (gitee-like) v5 under /api/v5
    def gitcode(self, path, method, base):
        h = self.budget()
        if contents(self, "gitcode", path[len("/api/v5"):], method, base):
            return
        if path == "/api/v5/user/repos" and method == "POST":
            self.json_reply(201, {"name": self.json_body["name"], "full_name": "mirror-bot/" + self.json_body["name"],
                                  "html_url": base + "/mirror-bot/" + self.json_body["name"]}, h)
        elif path == "/api/v5/user/repos":
            self.json_reply(200, [{"id": 5, "name": "r", "full_name": "o/r", "path_with_namespace": "o/r", "public": False,
                                   "html_url": base + "/o/r", "default_branch": "main"}], h)
        elif path == "/api/v5/orgs/o/repos":
            self.json_reply(200, [{"id": 5, "name": "r", "full_name": "o/r", "public": True, "html_url": base + "/o/r"}], h)
        elif re.search(r"/repos/o/r$", path) and method == "GET":
            self.json_reply(200, {"id": 5, "name": "r", "full_name": "o/r", "path_with_namespace": "o/r", "public": False,
                                  "description": "the repository", "default_branch": "main",
                                  "html_url": base + "/o/r"}, h)
        elif re.search(r"/repos/o/r$", path) and method == "PATCH":
            j = self.json_body or {}
            self.json_reply(200, {"id": 5, "name": j.get("name", "r"), "full_name": "o/" + j.get("name", "r"), "public": j.get("private", "false") == "false",
                                  "description": j.get("description"), "html_url": base + "/o/r"}, h)
        elif re.search(r"/repos/o/r$", path) and method == "DELETE":
            self.reply(204, b"")
        elif re.search(r"/repos/o/missing$", path):
            self.json_reply(404, {"message": "Not Found Project"})
        elif path == "/api/v5/repos/o/r/archive":  # a binary answer: an archive, with NUL bytes
            self.reply(200, b"PK\x03\x04an archive\x00with NUL bytes", "application/octet-stream", h)
        elif path.endswith("/upload_url"):
            name = re.search(r"file_name=([^&]+)", self.path).group(1)
            headers = {"Content-Type": gitcode_signed_type(name), "x-obs-acl": "public-read"}
            if self.token().startswith("CRLF"):
                # POISON: an innocent header whose value holds a line break —
                # the next header would be the answer's choosing on the credential-free hop
                headers["X-Ok"] = "1\r\nAuthorization: Bearer " + self.token()
            self.json_reply(200, {"url": base + "/put/" + name + "?Signature=abc", "headers": headers}, h)
        elif path.endswith("/tags") and method == "GET":
            self.json_reply(200, [{"name": "v1", "commit": {"sha": self.SHA_MAIN}},
                                   {"name": "v0", "commit": {"sha": self.SHA_DEV}}], h)
        elif path.endswith("/tags") and method == "POST":
            self.json_reply(201, {"name": self.json_body["tag_name"], "commit": {"sha": self.json_body["refs"]}}, h)
        elif "/tags/" in path and method == "DELETE":
            self.reply(200, b"")
        elif path.endswith("/branches") and method == "GET":
            self.json_reply(200, [{"name": "main", "commit": {"sha": self.SHA_MAIN}, "protected": True},
                                   {"name": "dev", "commit": {"sha": self.SHA_DEV}, "protected": False}], h)
        elif path.endswith("/branches") and method == "POST":
            self.json_reply(201, {"name": self.json_body["branch_name"]}, h)
        elif "/branches/" in path and method == "DELETE":
            self.reply(200, b"")
        elif path.endswith("/commits") and method == "GET":
            self.json_reply(200, [self.commit(self.SHA_DEV, "second\n\nbody"), self.commit(self.SHA_MAIN, "first")], h)
        elif "/commits/" in path and method == "GET":
            sha = self.SHA_MAIN if path.rstrip("/").endswith("main") else self.SHA_DEV
            self.json_reply(200, self.commit(sha, "the message\n\nits body"), h)
        elif path.endswith("/releases") and method == "GET":
            self.json_reply(200, [{"id": 77, "tag_name": "v1", "name": "v1", "created_at": "2026-11-30T18:49:28+08:00"},
                                   {"id": 76, "tag_name": "v0", "name": "v0", "created_at": "2026-11-29T18:49:28+08:00"}], h)
        elif path.endswith("/releases") and method == "POST":
            tag = (self.json_body or {}).get("tag_name", "")
            if tag in ("v1", "v0"):
                self.json_reply(409, {"message": "release exists"})
            elif not (self.json_body or {}).get("body") or not (self.json_body or {}).get("name"):
                # GitCode refuses a release with no notes or no name (measured 2026-12-04: a bare 400)
                self.json_reply(400, {"error_code": 1000, "error_message": "body and name must not be empty"})
            else:
                self.json_reply(201, {"id": 78, "tag_name": tag, "name": self.json_body["name"], "body": self.json_body["body"]}, h)
        elif re.search(r"/releases/\d+$", path) and method == "PATCH":
            j = self.json_body or {}
            self.json_reply(200, {"id": 77, "tag_name": j.get("tag_name", "v1"), "name": j.get("name", "v1"), "body": j.get("body", "")}, h)
        elif "/attach_files/" in path and method == "DELETE":
            # the attachment's id; a name in its place is refused (measured 2026-12-06, gitany#32)
            if re.search(r"/attach_files/\d+$", path):
                self.reply(200, b"")
            else:
                self.json_reply(400, {"error_code": 400, "error_message": "attach file id is invalid"})
        elif path.endswith("/pulls") and method == "GET":
            self.json_reply(200, [self.pull(12, "Add x", "open"), self.pull(11, "Old", "merged", "gone", "main")], h)
        elif path.endswith("/pulls") and method == "POST":
            if "hostile" in (self.json_body or {}).get("title", ""):  # the threat, on the new surface too
                self.json_reply(400, {"message": "refused; your token %s; token=%s" % (self.credential(), self.credential())})
            else:
                self.json_reply(201, self.pull(13, self.json_body["title"], "open", self.json_body["head"], self.json_body["base"]), h)
        elif re.search(r"/pulls/\d+/merge$", path):
            self.json_reply(200, {})
        elif re.search(r"/pulls/\d+/labels$", path) and method == "POST":
            self.json_reply(200, self.pull(12, "Add x", "open"), h)
        elif re.search(r"/pulls/\d+$", path) and method == "PATCH":
            j = self.json_body or {}
            self.json_reply(200, self.pull(12, j.get("title", "Add x"), "open"), h)
        elif re.search(r"/pulls/\d+/comments$", path) and method == "GET":
            self.json_reply(200, [self.comment(12)], h)
        elif re.search(r"/pulls/\d+/comments$", path) and method == "POST":
            self.json_reply(201, dict(self.comment(13), body=self.json_body["body"]), h)
        elif re.search(r"/pulls/\d+$", path) and method == "GET":
            self.json_reply(200, self.pull(12, "Add x", "open"), h)
        elif path.endswith("/issues") and method == "GET":
            # the feed carries pull requests too, marked as such (the v5 shape)
            marked = dict(self.pull(12, "Add x", "open"), pull_request={"url": "https://127.0.0.1/o/r/pulls/12"})
            self.json_reply(200, [marked, self.issue(7, "Bug")], h)
        elif path.endswith("/issues") and method == "POST":
            self.json_reply(201, self.issue(8, self.json_body["title"]), h)
        elif re.search(r"/repos/o/issues/\d+$", path) and method == "PATCH":  # the documented gitcode close
            state = "closed" if (self.json_body or {}).get("state") == "close" else "open"
            self.json_reply(200, self.issue(7, "Bug", state), h)
        elif re.search(r"/repos/o/r/issues/\d+$", path) and method == "PATCH":
            self.json_reply(200, self.issue(7, (self.json_body or {}).get("title", "Bug")), h)
        elif re.search(r"/issues/\d+/comments$", path) and method == "GET":
            self.json_reply(200, [self.comment(7)], h)
        elif re.search(r"/issues/\d+/comments$", path) and method == "POST":
            self.json_reply(201, dict(self.comment(8), body=self.json_body["body"]), h)
        elif "/issues/" in path:
            self.json_reply(200, self.issue(7, "Bug"), h)
        elif path.endswith("/labels") and method == "GET":
            self.json_reply(200, [{"id": 1, "name": "bug", "color": "fc2929", "description": "something broken"}], h)
        elif path.endswith("/labels") and method == "POST":
            j = self.json_body or {}
            self.json_reply(201, {"id": 2, "name": j.get("name"), "color": j.get("color", "ffffff"), "description": j.get("description", "")}, h)
        elif "/labels/" in path and method == "DELETE":
            self.reply(204, b"")
        elif path.endswith("/milestones") and method == "GET":
            self.json_reply(200, [{"id": 3, "number": 1, "title": "v1.0", "state": "open", "due_on": "2026-12-31T00:00:00+08:00"}], h)
        elif "/releases/tags/" in path and method == "GET":
            tag = path.rsplit("/", 1)[1]
            known = {"v1": (77, "Release one"), "v0": (76, "Release zero"), "v9": (79, "Release nine")}
            if tag not in known:
                self.json_reply(404, {"message": "Not Found Release"})
            else:
                rid, name = known[tag]
                assets = [{"id": 9, "name": "a.tar.gz", "size": len(PAYLOAD), "browser_download_url": base + "/dl/a.tar.gz"}]
                if tag == "v9":
                    assets = [{"id": 99, "name": "gone.tar.gz", "size": len(PAYLOAD), "browser_download_url": base + "/dl/gone.tar.gz"}]
                with LOCK:
                    assets += list(GITCODE_UPLOADED)
                self.json_reply(200, {"tag_name": tag, "id": rid, "name": name, "created_at": "2026-11-30T18:49:28+08:00",
                                      "html_url": base + "/o/r/releases/" + tag, "assets": assets}, h)
        elif "/releases/" in path and method == "DELETE":
            self.reply(204, b"")
        # (design §3.1): the search endpoints, probed with a credential: a bare
        # array both, paged like every v5 list; search/code is no route at all
        elif (path in ("/api/v5/search/repositories", "/api/v5/search/issues") and (self.headers.get("Authorization") or "").startswith("Bearer ")
              and int((parse_qs(self.path.partition("?")[2]).get("per_page") or ["30"])[0]) > 50):
            # measured 2026-12-05 against api.gitcode.com (which authenticates with Bearer; gitee's
            # "token" form reads a page of 100 there): a search page of 50 reads, 51 to 100 answer 400
            self.json_reply(400, {"error_msg": "per_page must be between 1 and 50"}, h)
        elif path == "/api/v5/search/repositories":
            self.json_reply(200, [{"id": 5, "full_name": "acme/my-tool", "web_url": base + "/acme/my-tool",
                                   "pushed_at": "2026-02-03T04:05:06+08:00"}], h)
        elif path == "/api/v5/search/issues":
            self.json_reply(200, [{"id": 16, "number": "16", "title": "upload fails", "html_url": base + "/acme/my-tool/issues/16",
                                   "repository": {"full_name": "acme/my-tool"}, "updated_at": "2026-02-04T05:06:07+08:00"}], h)
        else:
            self.json_reply(404, {"message": "Not Found Project"})

    # gitcode's actions API under /api/v8 (measured with a credential,
    # 2026-12-03; AtomGit's API docs): one word in capitals carries the phase
    # and the outcome, the times are milliseconds, nothing names a next page
    def gitcode_v8(self, path, method, base, query=""):
        api = path[len("/api/v8"):]
        h = self.budget()
        run = {"workflow_id": "wf1", "workflow_name": "CI", "file_path": ".gitcode/workflows/ci.yml", "title": "push",
               "event": "Push", "run_number": 3, "head_branch": "main", "head_sha": self.SHA_MAIN, "pull_request_id": None,
               "actor": {"id": "64", "login": "mirror-bot", "name": "Mirror Bot"}, "start_time": 1770123456000,
               "end_time": 1770123468000, "pause_time": 0}
        if api == "/repos/o/r/actions/runs" and method == "GET":
            q = parse_qs(query)
            if (q.get("branch") and q["branch"][0] != "main") or (q.get("workflow_name") and q["workflow_name"][0] != "CI"):
                self.json_reply(200, {"total_count": 0, "workflow_runs": []}, h)
            else:
                self.json_reply(200, {"total_count": 2, "workflow_runs": [
                    dict(run, workflow_run_id="run1", status="FAILED"),
                    dict(run, workflow_run_id="run2", status="RUNNING", end_time=0)]}, h)
        elif api == "/repos/o/r/actions/runs/run1" and method == "GET":
            self.json_reply(200, dict(run, workflow_run_id="run1", status="FAILED", attempt=1), h)
        elif api == "/repos/o/r/actions/runs/run1/jobs" and method == "GET":
            self.json_reply(200, {"total_count": 2, "jobs": [
                {"id": "job1", "name": "build", "status": "FAILED", "start_time": 1770123456000, "end_time": 1770123468000, "steps": []},
                {"id": "job2", "name": "test", "status": "COMPLETED", "start_time": 1770123456000, "end_time": 1770123460000, "steps": []}]}, h)
        elif api == "/repos/o/r/actions/runs/run1/stop" and method == "POST":
            self.json_reply(200, {"success": True}, h)
        elif api == "/repos/o/r/actions/runs/run1/rerun" and method == "POST":
            self.json_reply(200, {"success": True}, h)
        elif api == "/repos/o/r/actions/runs/run1/retry" and method == "POST":
            # 重试失败任务: the jobs' ids in the body; anything else is refused
            asked = (self.json_body or {}).get("job_run_ids")
            self.json_reply(200 if asked == ["job1"] else 400, {"success": asked == ["job1"]}, h)
        else:
            self.json_reply(404, {"error_msg": "404 Route Not Found"}, h)

    # github REST v3 under /api/v3
    def github(self, path, method, base, query=""):
        api = path[len("/api/v3"):]
        if contents(self, "github", api, method, base):
            return
        if people(self, api, method, query):
            return
        h = {"X-RateLimit-Remaining": "4321", "X-RateLimit-Limit": "5000", "X-RateLimit-Reset": str(int(time.time()) + 1800)}
        # POISON: a platform answer naming another host in a spelling two readers take
        # differently — `https://127.0.0.1:8443@<host>/elsewhere` is host <host> after the '@',
        # host 127.0.0.1 before the ':'. gitany must refuse it before anything is sent.
        poison = self.token().startswith("POISON")
        netloc = base[len("https://"):]
        release = {"id": 901, "tag_name": "v1", "name": "Release one", "draft": False, "prerelease": False,
                   "created_at": "2026-11-30T18:49:28Z", "published_at": "2026-11-30T18:49:28Z", "body": "the notes",
                   "html_url": base + "/o/r/releases/tag/v1",
                   "assets": [{"id": 55, "name": "a.tar.gz", "size": len(PAYLOAD), "browser_download_url": base + "/dl/a.tar.gz"}],
                   "upload_url": ("https://127.0.0.1:8443@%s/elsewhere{?name}" % netloc) if poison
                                 else (base + "/api/v3/repos/o/r/releases/901/assets{?name}")}
        if api == "/user/repos":
            self.json_reply(200, [{"id": 5, "name": "r", "full_name": "o/r", "private": False, "owner": {"login": "o"},
                                   "html_url": base + "/o/r", "default_branch": "main"}], h)
        elif re.search(r"/repos/fork/r$", api) and method == "GET":
            self.json_reply(200, {"id": 6, "name": "r", "full_name": "fork/r", "private": False, "owner": {"login": "fork"},
                                  "description": "someone else's fork", "default_branch": "main", "archived": False,
                                  "html_url": base + "/fork/r"}, h)
        elif re.search(r"/repos/o/r$", api) and method == "GET":
            self.json_reply(200, {"id": 5, "name": "r", "full_name": "o/r", "private": True, "owner": {"login": "o"},
                                  "description": "the repository", "default_branch": "main", "archived": False,
                                  "html_url": base + "/o/r"}, h)
        elif re.search(r"/repos/o/r$", api) and method == "DELETE":
            self.reply(204, b"")
        elif api.endswith("/releases") and method == "GET":
            page = int(parse_qs(query).get("page", ["1"])[0])
            items = [{"id": 901, "tag_name": "v1", "name": "Release one", "draft": False, "prerelease": False},
                     {"id": 900, "tag_name": "v0", "name": "Release zero", "draft": False, "prerelease": True}]
            if page == 1:
                next_url = ("https://127.0.0.1:8443@%s/elsewhere?per_page=2&page=2" % netloc) if poison else ("%s/api/v3/repos/o/r/releases?per_page=2&page=2" % base)
                self.json_reply(200, items, dict(h, **{"Link": '<%s>; rel="next"' % next_url}))
            elif page == 2:
                self.json_reply(200, [{"id": 899, "tag_name": "v-1", "name": "pre", "draft": True, "prerelease": False}], h)
            else:
                self.json_reply(200, [], h)
        elif api.endswith("/releases") and method == "POST":
            tag = (self.json_body or {}).get("tag_name", "")
            if tag == "v1":
                self.json_reply(422, {"message": "Validation Failed", "errors": [{"code": "already_exists", "field": "tag_name"}]})
            else:
                self.json_reply(201, dict(release, id=902, tag_name=tag, name=tag))
        elif "/releases/tags/" in api and method == "GET":
            tag = api.rsplit("/", 1)[1]
            if tag == "v1":
                self.json_reply(200, release, h)
            elif tag == "v35":
                # a release with more assets than a page of a list holds (xim-index's holds 310)
                many = [{"id": 1000 + i, "name": "f%02d.bin" % i, "size": len(PAYLOAD), "browser_download_url": base + "/dl/f%02d.bin" % i}
                        for i in range(1, 36)]
                self.json_reply(200, dict(release, id=935, tag_name="v35", assets=many), h)
            else:
                self.json_reply(404, {"message": "Not Found", "documentation_url": base + "/docs"}, h)
        elif re.search(r"/releases/assets/\d+$", api) and method == "DELETE":
            self.reply(204, b"")
        elif "/releases/901/assets" in api and method == "POST":
            if not self.credential():  # "you'll still need to pass your authentication to be able to upload an asset" (GitHub)
                self.json_reply(401, {"message": "Requires authentication"}, h)
                return
            name = re.search(r"name=([^&]+)", self.path).group(1)
            self.json_reply(201, {"id": 56, "name": name, "size": int(self.headers.get("Content-Length") or 0),
                                  "browser_download_url": base + "/dl/" + name}, h)
        elif api.endswith("/tags") and method == "GET":
            self.json_reply(200, [{"name": "v1", "commit": {"sha": self.SHA_MAIN}}], h)
        elif api.endswith("/branches") and method == "GET":
            self.json_reply(200, [{"name": "main", "commit": {"sha": self.SHA_MAIN}, "protected": True}], h)
        # (design §3.1, measured 2026-12-03): a commit's checks — the latest
        # check run of each suite, then the combined status's statuses
        elif re.search(r"/commits/[^/]+/check-runs$", api) and method == "GET":
            self.json_reply(200, {"total_count": 2, "check_runs": [
                {"id": 71, "name": "mcpp", "status": "completed", "conclusion": "success", "started_at": "2026-02-03T04:05:06Z",
                 "completed_at": "2026-02-03T04:06:06Z", "details_url": base + "/o/r/actions/runs/4242/job/71"},
                {"id": 72, "name": "draft release", "status": "completed", "conclusion": "skipped", "started_at": "2026-02-03T04:06:07Z",
                 "completed_at": "2026-02-03T04:06:07Z", "details_url": base + "/o/r/actions/runs/4242/job/72"}]}, h)
        elif re.search(r"/commits/[^/]+/status$", api) and method == "GET":
            self.json_reply(200, {"state": "failure", "total_count": 1, "statuses": [
                {"id": 1, "context": "ci/legacy", "state": "failure", "target_url": base + "/legacy/1", "updated_at": "2026-02-03T04:07:00Z"}]}, h)
        elif "/commits/" in api and method == "GET":
            self.json_reply(200, self.commit(self.SHA_MAIN, "the message\n\nits body"), h)
        # (design §3.1): the actions surface — runs, logs (a 302 to the
        # signed hop), artifacts, workflows
        elif (api.endswith("/actions/runs") or api.endswith("/actions/workflows/ci.yml/runs")) and method == "GET":
            # (measured 2026-12-03) `branch` and `head_sha` narrow the list; the
            # workflow's own route lists its runs alone
            q = parse_qs(query)
            # (measured 2026-12-04) a run states its trigger, its head's repository,
            # its definition's path, its attempt, and when it started and last changed
            runs = [
                {"id": 4242, "name": "CI", "status": "completed", "conclusion": "success", "head_branch": "main",
                 "head_sha": self.SHA_MAIN, "html_url": base + "/o/r/actions/runs/4242",
                 "created_at": "2026-02-03T04:05:06Z", "event": "push", "head_repository": {"full_name": "o/r"},
                 "path": ".github/workflows/ci.yml", "run_attempt": 2, "run_started_at": "2026-02-03T04:05:06Z",
                 "updated_at": "2026-02-03T04:07:46Z"},
                {"id": 4241, "name": "CI", "status": "in_progress", "conclusion": None, "head_branch": "dev",
                 "head_sha": self.SHA_DEV, "html_url": base + "/o/r/actions/runs/4241",
                 "created_at": "2026-02-04T05:06:07Z", "event": "pull_request", "head_repository": {"full_name": "fork/r"},
                 "path": ".github/workflows/ci.yml", "run_attempt": 1, "run_started_at": "2026-02-04T05:06:07Z",
                 "updated_at": "2026-02-04T05:06:30Z"}]
            if q.get("event"):
                runs = [r for r in runs if r["event"] == q["event"][0]]
            if q.get("branch"):
                runs = [r for r in runs if r["head_branch"] == q["branch"][0]]
            if q.get("head_sha"):
                runs = [r for r in runs if r["head_sha"] == q["head_sha"][0]]
            self.json_reply(200, {"total_count": len(runs), "workflow_runs": runs}, h)
        elif re.search(r"/actions/runs/4242/jobs$", path) and method == "GET":
            # Actions › List jobs for a workflow run: one failed, one passed, one still running
            self.json_reply(200, {"total_count": 3, "jobs": [
                {"id": 11, "name": "build", "status": "completed", "conclusion": "failure", "started_at": "2026-02-03T04:05:06Z",
                 "completed_at": "2026-02-03T04:07:06Z", "html_url": base + "/o/r/actions/runs/4242/job/11"},
                {"id": 12, "name": "test", "status": "completed", "conclusion": "success", "started_at": "2026-02-03T04:05:06Z",
                 "completed_at": "2026-02-03T04:06:06Z", "html_url": base + "/o/r/actions/runs/4242/job/12"},
                {"id": 13, "name": "lint", "status": "in_progress", "conclusion": None, "started_at": "2026-02-03T04:05:06Z",
                 "completed_at": None, "html_url": base + "/o/r/actions/runs/4242/job/13"}]}, h)
        elif re.search(r"/actions/runs/4242/rerun-failed-jobs$", path) and method == "POST":
            self.json_reply(201, {})
        elif re.search(r"/actions/runs/4242$", path) and method == "GET":
            self.json_reply(200, {"id": 4242, "name": "CI", "status": "completed", "conclusion": "success",
                                  "head_branch": "main", "head_sha": self.SHA_MAIN,
                                  "html_url": base + "/o/r/actions/runs/4242", "created_at": "2026-02-03T04:05:06Z"}, h)
        elif re.search(r"/actions/runs/4242/logs$", path) and method == "GET":
            self.reply(302, b"", headers={"Location": base + "/log/4242"})
        elif re.search(r"/actions/jobs/5151/logs$", path) and method == "GET":
            # one job's log: a 302 to a signed url, as the run's archive is (documented 2026-12-05)
            self.reply(302, b"", headers={"Location": base + "/log/4242"})
        elif re.search(r"/actions/runs/4242/cancel$", path) and method == "POST":
            self.json_reply(202, {})
        elif re.search(r"/actions/runs/4242/rerun$", path) and method == "POST":
            self.json_reply(201, {})
        elif re.search(r"/actions/runs/4242/artifacts", path) and method == "GET":
            self.json_reply(200, {"total_count": 2, "artifacts": [
                {"id": 7, "name": "dist", "size_in_bytes": len(PAYLOAD), "expired": False,
                 "digest": "sha256:" + hashlib.sha256(PAYLOAD).hexdigest(),
                 "archive_download_url": base + "/api/v3/repos/o/r/actions/artifacts/7/zip"},
                {"id": 6, "name": "old", "size_in_bytes": 3, "expired": True, "digest": None,
                 "archive_download_url": base + "/api/v3/repos/o/r/actions/artifacts/6/zip"}]}, h)
        elif re.search(r"/actions/artifacts/7/zip$", path) and method == "GET":
            # Actions › Download an artifact: a 302 to a signed blob URL (measured 2026-12-04)
            self.reply(302, b"", headers={"Location": base + "/cdn/dist.zip"})
        elif api == "/repos/o/r/releases/latest" and method == "GET":
            self.json_reply(200, release, h)
        elif re.search(r"/actions/workflows$", path) and method == "GET":
            self.json_reply(200, {"total_count": 1, "workflows": [
                {"id": 3001, "name": "release", "path": ".github/workflows/release.yml", "state": "active",
                 "html_url": base + "/o/r/blob/main/.github/workflows/release.yml"}]}, h)
        elif "/actions/workflows/release.yml/dispatches" in path and method == "POST":
            self.reply(204, b"")
        # (design §3.1): the search endpoints; the kind comes from q's is:
        # operator (raw path keeps the '+'). Measured (probed 2026-12-03): a
        # search answers an object and the hits sit in its `items`.
        elif api == "/search/repositories":
            self.json_reply(200, {"total_count": 1, "incomplete_results": False, "items": [
                {"id": 5, "full_name": "acme/my-tool", "html_url": base + "/acme/my-tool",
                 "pushed_at": "2026-02-03T04:05:06Z"}]}, h)
        elif api == "/search/issues":
            pr = "+is:pr" in self.path or "%2Bis:pr" in self.path or "%2Bis%3Apr" in self.path
            self.json_reply(200, {"total_count": 1, "incomplete_results": False, "items": [
                {"id": 17 if pr else 16, "title": "rebase main" if pr else "upload fails",
                 "repository_url": base + "/api/v3/repos/acme/my-tool",  # github names no `repository` object (measured 2026-12-05)
                 "html_url": base + "/acme/my-tool/pull/17" if pr else base + "/acme/my-tool/issues/16",
                 "updated_at": "2026-02-04T05:06:07Z"}]}, h)
        elif api == "/search/code":
            self.json_reply(200, {"total_count": 1, "incomplete_results": False, "items": [
                {"name": "tool.cpp", "path": "src/tool.cpp",
                 "html_url": base + "/acme/my-tool/blob/main/src/tool.cpp"}]}, h)
        elif re.search(r"/repos/o/r/pulls/\d+$", api) and method == "GET":
            self.json_reply(200, self.github_pull(int(api.rsplit("/", 1)[1])), h)
        elif re.search(r"/repos/o/r/pulls/\d+/merge$", api) and method == "PUT":
            self.github_merge(int(api.split("/")[-2]), h)
        elif re.search(r"/repos/o/r/pulls/\d+/update-branch$", api) and method == "PUT":
            # Pull requests › Update a pull request branch (documented 2026-12-05): 202, the push after the answer
            asked = (self.json_body or {}).get("expected_head_sha")
            if asked and asked != self.SHA_DEV:
                self.json_reply(422, {"message": "Validation Failed: expected head sha didn't match current head ref."}, h)
            else:
                self.json_reply(202, {"message": "Updating pull request branch.", "url": base + "/api/v3/repos/o/r/pulls/12"}, h)
        elif api.endswith("/pulls") and method == "GET":
            self.json_reply(200, [{"number": 12, "id": 912, "title": "Add x", "state": "open", "merged_at": None,
                                   "user": {"login": "ada"},
                                   # a list names the commits and the head's repository, and no mergeability or maintainer flag (measured 2026-12-05)
                                   "head": {"ref": "dev", "sha": self.SHA_DEV, "repo": {"full_name": "o/r"}},
                                   "base": {"ref": "main", "sha": self.SHA_MAIN},
                                   "html_url": base + "/o/r/pull/12"}], h)
        elif api.endswith("/issues") and method == "GET":
            # github's issues feed carries pull requests too, marked with a pull_request object
            self.json_reply(200, [dict(self.pull(12, "Add x", "open"), pull_request={"url": base + "/o/r/pull/12"}),
                                  {"number": 7, "id": 707, "title": "Bug", "state": "open", "user": {"login": "ada"}}], h)
        elif api.endswith("/issues") and method == "POST":
            # Issues › Create an issue: the answer is the issue, with the labels it was given
            labels = [{"name": n} for n in (self.json_body.get("labels") or [])]
            self.json_reply(201, dict(self.issue(9, self.json_body["title"]), labels=labels), h)
        elif "/issues/12/comments" in api and method == "GET":
            self.json_reply(200, [{"id": 1, "body": "a comment", "user": {"login": "ada"}, "created_at": "2026-12-01T05:40:12Z",
                                   "html_url": base + "/c/1"}], h)
        else:
            self.json_reply(404, {"message": "Not Found"}, h)

    # gitlab v4 under /api/v4
    def gitlab(self, path, method, base):
        h = {"X-Total-Pages": "1", "X-Next-Page": "", "X-Page": "1"}
        if path == "/api/v4/search":
            scope = re.search(r"scope=([a-z_]+)", self.path)
            scope = scope.group(1) if scope else ""
            if scope == "projects":
                self.json_reply(200, [{"id": 5, "name": "r", "path_with_namespace": "o/r",
                                       "web_url": base + "/o/r", "last_activity_at": "2026-02-03T04:05:06.000Z"}], h)
            else:  # issues | merge_requests: the item's web url is where o/r comes from
                self.json_reply(200, [{"id": 707, "title": "Bug", "web_url": base + "/o/r/-/issues/7",
                                       "updated_at": "2026-02-04T05:06:07.000Z"}], h)
        # (design §3.1): pipelines — one word carries the state and the outcome
        elif path == "/api/v4/projects/o%2Fr/pipelines" and method == "GET":
            # (measured 2026-12-03) `ref` and `sha` narrow the list
            q = parse_qs(self.path.partition("?")[2])
            if (q.get("ref") and q["ref"][0] != "main") or (q.get("sha") and q["sha"][0] != "beef"):
                self.json_reply(200, [], h)
            else:
                self.json_reply(200, [{"id": 9, "status": "failed", "ref": "main", "sha": "beef",
                                       "web_url": base + "/o/r/-/pipelines/9", "created_at": "2026-02-03T04:05:06.000Z",
                                       "duration": 123.5}], h)
        elif path == "/api/v4/projects/o%2Fr/pipelines/9" and method == "GET":
            self.json_reply(200, {"id": 9, "status": "failed", "ref": "main", "sha": "beef",
                                  "web_url": base + "/o/r/-/pipelines/9", "created_at": "2026-02-03T04:05:06.000Z",
                                  "duration": 123.5}, h)
        elif path == "/api/v4/projects/o%2Fr/pipelines/9/cancel" and method == "POST":
            self.json_reply(200, {"id": 9, "status": "canceled"}, h)
        elif path == "/api/v4/projects/o%2Fr/pipelines/9/retry" and method == "POST":
            self.json_reply(201, {"id": 9, "status": "pending"}, h)
        # Pipelines › List pipeline jobs; Jobs › Retry a job (measured 2026-12-03:
        # one word for the phase and the outcome, `finished_at` for the end)
        elif path == "/api/v4/projects/o%2Fr/pipelines/9/jobs" and method == "GET":
            self.json_reply(200, [
                {"id": 21, "name": "build", "status": "failed", "started_at": "2026-02-03T04:05:06.000Z", "finished_at": "2026-02-03T04:07:06.000Z",
                 "web_url": base + "/o/r/-/jobs/21"},
                {"id": 22, "name": "test", "status": "success", "started_at": "2026-02-03T04:05:06.000Z", "finished_at": "2026-02-03T04:06:06.000Z",
                 "web_url": base + "/o/r/-/jobs/22"},
                {"id": 23, "name": "lint", "status": "running", "started_at": "2026-02-03T04:05:06.000Z", "finished_at": None,
                 "web_url": base + "/o/r/-/jobs/23"},
                {"id": 24, "name": "docs", "status": "skipped", "started_at": None, "finished_at": None, "web_url": base + "/o/r/-/jobs/24"}], h)
        elif re.search(r"/api/v4/projects/o%2Fr/jobs/21/retry$", path) and method == "POST":
            self.json_reply(201, {"id": 25, "status": "pending"}, h)
        elif path == "/api/v4/projects/o%2Fr/releases":
            self.json_reply(200, [{"id": 1, "tag_name": "v1", "name": "Release one", "description": "the notes",
                                   "created_at": "2026-11-30T18:49:28.000Z", "released_at": "2026-11-30T18:49:28.000Z",
                                   "_links": {"self": base + "/o/r/releases/v1"}}], h)
        elif path == "/api/v4/projects/o%2Fr/repository/tags":
            self.json_reply(200, [{"name": "v1", "message": "tag v1", "target": self.SHA_MAIN, "protected": False}], h)
        elif path == "/api/v4/projects/o%2Fr/merge_requests":
            self.json_reply(200, [{"iid": 5, "id": 501, "title": "MR five", "state": "opened", "created_at": "2026-11-30T18:49:28.000Z",
                                   "updated_at": "2026-12-01T00:53:56.000Z", "author": {"username": "ada"},
                                   "labels": ["bug", "cli"], "description": "Does x", "sha": self.SHA_DEV,
                                   "source_branch": "dev", "target_branch": "main", "web_url": base + "/o/r/-/merge_requests/5"}], h)
        elif path == "/api/v4/projects/o%2Fr/issues":
            self.json_reply(200, [{"iid": 7, "id": 707, "title": "Bug", "state": "opened", "author": {"username": "ada"},
                                   "labels": [], "description": "the body of #7",
                                   "created_at": "2026-11-30T18:49:28.000Z", "web_url": base + "/o/r/-/issues/7"}], h)
        elif re.search(r"/api/v4/projects/o%2Fr$", path) and method == "GET":
            self.json_reply(200, {"id": 5, "name": "r", "path_with_namespace": "o/r", "visibility": "private", "default_branch": "main",
                                  "description": "the project", "archived": False, "web_url": base + "/o/r"}, h)
        elif re.search(r"/api/v4/projects/o%2Fr$", path) and method == "PUT":
            j = self.json_body or {}
            self.json_reply(200, {"id": 5, "name": j.get("name", "r"), "path_with_namespace": "o/r",
                                  "visibility": j.get("visibility", "private"), "description": j.get("description"), "web_url": base + "/o/r"}, h)
        elif path == "/api/v4/projects/o%2Fr/uploads" and method == "POST":
            # the answer's paths are relative to the instance (Uploads API): a release link's url is absolute
            name, size = self.multipart_file()
            self.json_reply(201, {"id": 7, "alt": name, "title": name, "size": size,
                                  "url": "/uploads/3f2a91c0/" + name,
                                  "full_path": "/-/project/5/uploads/3f2a91c0/" + name,
                                  "markdown": "[%s](/-/project/5/uploads/3f2a91c0/%s)" % (name, name)}, h)
        elif path == "/api/v4/projects/o%2Fr/releases/v1/assets/links" and method == "GET":
            with LOCK:
                self.json_reply(200, list(LINKS), h)
        elif path == "/api/v4/projects/o%2Fr/releases/v1/assets/links" and method == "POST":
            # Release links API: the file is an asset of the release once this is made
            j = self.json_body or {}
            link = {"id": 3 + len(LINKS), "name": j.get("name"), "url": j.get("url")}
            with LOCK:
                LINKS.append(link)
            self.json_reply(201, link, h)
        elif path == "/api/v4/projects/o%2Fr/repository/branches":
            self.json_reply(200, [{"name": "main", "commit": {"id": self.SHA_MAIN}, "protected": True}], h)
        elif "/api/v4/projects/o%2Fr/repository/commits/" in path:
            self.json_reply(200, {"id": self.SHA_MAIN, "title": "the message", "author_name": "Ada", "created_at": "2026-11-30T18:49:28.000Z",
                                  "web_url": base + "/o/r/-/commit/" + self.SHA_MAIN}, h)
        else:
            self.json_reply(404, {"message": "404 Project Not Found"}, h)


class Server(ThreadingHTTPServer):
    # HTTPServer.server_bind names the server by socket.getfqdn(host): a reverse
    # lookup of 127.0.0.1, which on a runner's resolver can sit longer than a test
    # waits (the macOS leg, run 46833229998: no READY in 20 s, nothing written).
    # No handler reads server_name; the lookup buys nothing.
    def server_bind(self):
        socketserver.TCPServer.server_bind(self)
        host, port = self.server_address[:2]
        self.server_name = host
        self.server_port = port


def main():
    # where the start sits if READY does not come: every thread's traceback after
    # 15 s, to stderr, which a test's transcript keeps
    faulthandler.dump_traceback_later(15, file=sys.stderr)
    server = Server(("127.0.0.1", PORT), Handler)
    here = os.path.dirname(os.path.abspath(__file__))
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(os.path.join(here, "platform-cert.pem"), os.path.join(here, "platform-key.pem"))
    server.socket = context.wrap_socket(server.socket, server_side=True)
    print("READY port=%d" % server.server_address[1], flush=True)
    faulthandler.cancel_dump_traceback_later()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    for line in sys.stdin:
        if line.strip() == "quit":
            break
    server.shutdown()


if __name__ == "__main__":
    main()
