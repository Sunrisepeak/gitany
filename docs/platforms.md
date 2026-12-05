# Platform files

**English** | [简体中文](platforms.zh-CN.md)

A platform file states an HTTPS API in gitany's terms: where its API is, which hosts its token may
reach, the header a token travels in, and one row per operation the verbs use. The four built-in
platforms are written in the same grammar — `gitany platforms show gitee` prints one as a file —
so a platform of your own is a built-in, edited. The commands: [the platforms skill](gitany-skills/gitany-platforms/SKILL.md).

## The workflow

```console
gitany platforms show gitee > intra.toml
gitany platforms validate intra.toml
gitany platforms add intra.toml
gitany auth add my-intra --platform intra
gitany release list -R intra.example.com/owner/repo
```

1. **Start from a built-in.** Its rows are the model of every verb, and every verb of the
   catalog is either served by a row or declared under `[support]` — a file is complete or it is
   refused.
2. **Edit the facts** — `id`, `api_base`, `api_path`, `web_host`, `auth_header` — and state
   `hosts`, which `show` does not print for a built-in.
3. **Edit the rows** your platform serves; declare the rest `unsupported` or `planned` with a
   reason.
4. **Validate**: grammar and trust model, no network; exit 2 names every problem.
5. **Add**: installs as `~/.gitany/platforms/<id>.toml` (0600).

For one run without installing — a test, CI — pass `--platform-file intra.toml` to any command.

## The facts

| Key | Meaning |
|---|---|
| `schema` | `"gitany.platform.v1"` |
| `id` | `[a-z0-9][a-z0-9_-]*`, two or more characters; a built-in's id is refused, never merged |
| `api_base` | `https://…`, no query, no wildcard; its host must be one of `hosts` |
| `api_path` | the path that follows a self-managed host's name: the base is `https://<host><api_path>` when an account names another host than the platform's own |
| `auth_header` | `Name: scheme` (`Authorization: Bearer` → `Authorization: Bearer <token>`) or a bare `Name` (`PRIVATE-TOKEN` → `PRIVATE-TOKEN: <token>`) |
| `header_auth` | whether that header form was verified against the platform; `false` refuses the token unless `--allow-query-auth` acknowledges the degradation (never in CI) |
| `web_host` | the host a web URL is built on — the host `-R host/owner/repo` names |
| `permissions_header` | optional: the response header naming the permissions a refusal needed (github's `X-Accepted-GitHub-Permissions`); on a 403 `error.permissions` carries it as spelled, and the remedy names what to add |
| `hosts` | the allow-list: bare hosts, no wildcard, no scheme; a token reaches only these |
| `caps` | optional: `repo.create`, `repo.delete`, `release.delete`, `immutable_release`, `asset_sha256_remote` |
| `[rate_limit]` | `remaining`, `reset`, `limit` — response header names; `rps`, `burst` — the budget |
| `[paging]` | `next`, `total`, `page` — three response header names, given together; a row's `page = "page_param"` pages by query instead |

## Support

```toml
[support]
"pr.close"    = "unsupported"
"search.code" = "unsupported"
"run.list"    = "planned"

[support.reasons]
"pr.close"    = "nothing verified says a pull request can be closed through the API"
"search.code" = "the platform publishes no code search endpoint"
"run.list"    = "the actions route is unverified until probed with a credential"
```

An option whose words a platform serves only in part is declared too; the other words are refused before any request, with the reason:

```toml
[[option_values]]
op     = "pr.merge"
option = "method"
values = ["merge", "squash"]
reason = "a merge request is merged or squashed into its target; a rebase onto it is another endpoint there"
```

An empty `values = []` says the platform serves no word of that option at all: a flag such as `pr.merge --admin`
is then refused by name, with the reason, until the platform's behaviour is measured.

Every verb of the catalog (`gitany schema` lists them) is served by a row or declared here as
`supported`, `unsupported` or `planned`; never both a row and a declaration other than
`supported`. An `unsupported` or `planned` verb needs its reason. A refused verb answers
`kind: "unsupported"`, exit 2, with that reason — never a silent fall-through to another platform.

## Rows

```toml
[[rows]]
op     = "tag.list"
method = "GET"
path   = "repos/{owner}/{repo}/tags"
query  = "per_page={#limit}&page={#page}"
page   = "page_param"
headers = ["Accept: application/json"]
fields = [{ to = "name", from = "/name", conv = "text" }, { to = "sha", from = "/commit/sha", conv = "text" }]

[[rows]]
op     = "tag.create"
method = "POST"
path   = "repos/{owner}/{repo}/tags"
body   = '{{"tag_name":{name},"refs":{sha}}}'
headers = ["Accept: application/json", "Content-Type: application/json"]
```

| Key | Meaning |
|---|---|
| `op` | a verb of the catalog, `noun.verb` |
| `method` | `GET`, `POST`, `PATCH`, `DELETE` |
| `path` | with `{owner}` `{repo}` and the verb's own arguments; relative to `api_base`, or from the host's root when it starts with `//` (GitCode's actions are `/api/v8`, beside a `/api/v5` base) |
| `query` | a query template; `{#limit}`, `{#page}` are the list's own variables; `{?key=name}` is an extra parameter, `&key=value`, sent only when the variable is given |
| `body` | a JSON template: `{name}` puts the value as a JSON string, `{=name}` escapes it inside a string of yours |
| `page` | `none`, `link_next`, `next_header` or `page_param` |
| `page_size` | the largest page the route serves, `1` to `100`, where it is below the core's 100 (GitCode's search: 50, and 51 and over answer 400); the core reads whole pages of this size and trims |
| `items` | a JSON pointer to the array inside an answer |
| `fields` | `[{ to, from, conv }]`: an answer field read from a JSON pointer and converted — `text`, `id`, `number`, `boolean`, `first_line`, `state`, `rfc3339`, `epoch_ms` (a platform's milliseconds; 0 reads null), `size`, `present`, `base_name`, `dir_name`, `web_repo`, `names` (an array of objects → their `name`, an array of strings as is), `result_word` (a status word that is the phase and the outcome both → `success | failure | cancelled | skipped | timed_out`), `digest` (`sha256:<hex>` or `<hex>` → the lowercase hex; another algorithm's digest reads null) |
| `headers` | fixed headers, `Name: value` |
| `vars` | `[{ name, tmpl, map }]`: a variable computed before the request |
| `body_fields` | `[{ name, from, type, truth, required }]`: a create's or an edit's body, assembled from the flags (`type` is `string`, `bool` or `number`; a `bool` names its `truth`) |
| `body_arrays`, `body_pairs` | `[{ name, from, split }]`: a member that is the option's value split into an array; `[{ name, from, item_sep, kv_sep }]`: a member that is an object of its `key=value` items (a dispatch's inputs) |
| `steps`, `uploaded_url_pointer`, `stamp` | the upload's hops: a prepared target, then the bytes — copy them from a built-in |
| `skip_when_present`, `nested_to`, `nested_from`, `nested_fields`, `when`, `post` | the refinements a platform's answer shape needs; `when` is `"x"`, `"!x"`, `"x=v"` or `"!x=v"`; `platforms show` of a built-in is the reference |

Four ops are a flow's request rather than a verb of their own: `release.latest` (`release get
--latest`), `run.download` (an artifact's archive for `run download`; its answer is the
redirect to the bytes), and `file.get`, `file.put` (`file get | put`). A file's rows name the
path as `{#path}`: the flow encodes it segment by segment and refuses `..`, `.`, a leading `/`, a
backslash and control characters before the row is rendered. A put's body takes `message`,
`content` (base64, made by the flow), `branch`, and `sha` when it replaces; a platform that
creates with one method and replaces with another states two rows, `when = "!sha"` and
`when = "sha"` (GitCode and Gitee: `POST`, then `PUT`).

## What validate keeps

- `api_base` is `https`, without a query or a wildcard, and its host is one of `hosts`; `hosts`
  is not empty, and carries no wildcard, userinfo, scheme or space.
- `auth_header` is `Name: scheme` or `Name`: the name is letters, digits and hyphens; the scheme
  is one word.
- The templates name only the verb's arguments and options and the flow's own variables —
  `owner`, `repo`, `limit`, `page`, `project`; `fields` are JSON pointers; the enumerated words
  are the ones above.
- The file loads only from `~/.gitany/platforms/<id>.toml` (0600, a regular file) or an explicit
  `--platform-file` — never from a working directory.
- Not part of validate, but what the core holds a row to: the `sha` a `file.get` row maps is the git blob
  id of the file's bytes (SHA-1, 40 hex digits), and `gitany file get` checks the bytes it read against it
  (exit 6); a row whose `sha` is something else should map none.
- A file written for an earlier release loads even when it does not declare an op a later release added:
  that op reads as undeclared and is refused by name (`gitany platforms show <id>`); `platforms validate`
  and `platforms add` still ask for every op.

The security boundary these rules keep: [the output contract](contract.md).
