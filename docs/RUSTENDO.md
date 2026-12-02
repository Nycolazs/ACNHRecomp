# Rustendo

Rustendo is a self-hostable server for ACNH's online play, offered as an alternative to [Nextendo](NEXTENDO.md).
Choose **Rustendo** as the network mode (launcher, or in-game Settings > Online), or in `config.ini`:

```ini
[online]
mode = rustendo
```

Its account API is a variant of Nextendo's, so sign-in, friends and presence run through the same code
(`nextendo.cpp`); what differs, and what only Rustendo has, is in `runtime/src/rustendo.cpp` (`rustendo.h`).

## Servers

By default the game plays on the live server: browser sign-in at `https://rustendo.network`, game servers at
`188.40.72.254`. The website is behind Cloudflare, which passes only its HTTPS, so the Nintendo names go to the
server's own address. The NAT check needs two different IPv4 addresses, both answering on UDP 10025: `nncs1` is
`188.40.72.254`, `nncs2` is `188.40.72.239`.

**Custom server** (under the sign-in button) chooses another Rustendo server:

```ini
[online]
mode = rustendo
rustendo.custom = 1
rustendo_api = http://127.0.0.1:8090
rustendo.server = 127.0.0.1
rustendo.nat = 127.0.0.2
rustendo.tls_pins = <base64 sha256 of the server's public key>
```

| Key | Purpose | Default |
|---|---|---|
| `rustendo_api` | The server's website, for browser sign-in and the API | `http://127.0.0.1:8090` |
| `rustendo.server` | Address the Nintendo names resolve to: an IP (IPv4 or IPv6), or a host name not behind a proxy | `127.0.0.1` |
| `rustendo.nat` | Second NAT-check address; must differ from `rustendo.server` | `127.0.0.2` |
| `rustendo.tls_pins` | The game servers' keys, comma-separated (the log names a refused key) | none |

The environment variables `RUSTENDO_API`, `RUSTENDO_SERVER_IP` and `RUSTENDO_NAT_IP` override these; `RUSTENDO_API`
also turns on Rustendo mode and Custom server.

## Sign-in and tokens

Sign in on the website and press **Allow** (OAuth with PKCE and a loopback redirect: the password never reaches
Project Dodo). The game's `id_token` comes signed by the server (`GET /api/game/id-token`).

The sign-in is kept in `<data root>/rustendo_network_account.json` (live server) or `rustendo_account.json` (custom
server), apart from Nextendo's, so switching never sends one server's tokens to another. Do not share those files.

Online play needs only a confirmed e-mail address on the account: the server refuses a game token until it is
confirmed. Island Backups (cloud saves) also need the account's Discord linked.

On Rustendo the game names players by their NEX pid, which the game servers know them by. A save taken online under
another network's id belongs to that account.

## TLS

As with Nextendo, the game servers' public key is pinned instead of checking a certificate chain. The live server's
key is built in; a custom server's goes in `rustendo.tls_pins`.

When a game server presents another key, the game asks the website (`GET /api/tls-pins`, at most once a minute) and
accepts the keys it announces, so a replaced certificate needs no new build. It asks only over HTTPS, where the
website's own certificate vouches for the answer: a custom server at an `http://` address still needs
`rustendo.tls_pins`.

## IPv6 servers

The Switch speaks IPv4 only. When the server's address is IPv6 (a host with no public IPv4), the game is given a
placeholder IPv4 for it from `198.18.0.0/15`, and host sockets are dual-stack IPv6 ones (`hle_hostnet.cpp`). With an
IPv4 server nothing changes.

## Rustendo-only services

| Service | Where | What |
|---|---|---|
| Island Backups | `hle_olsc.cpp` | Each backup is also uploaded to the server (`/api/saves`, one per account; retried at the next boot when it fails). The restore list offers the server's copy when it is newer than this computer's. Needs the `saves` scope. |
| Server status | `rustendo_status.cpp` | **Check server status** on the Online page reads the server's own status page (`/api/status`: each service operational, degraded or outage) and checks that this computer reaches the game servers. |
| BCAT | `hle_bcat.cpp` | The delivery cache (events) is synced from `/api/bcat` once per boot into `<data root>/bcat/<title id>/`. Offline, the last synced files are kept. |

## Error codes

What the server refuses shows on the Online page (Settings > Online, and the launcher) as a coded line. The game's
own codes (`2306-0802` and the like) show there too, with what is known of them.

| Code | Meaning | What to do |
|---|---|---|
| `RUS-101` | The account's e-mail address is not confirmed: no online play | Confirm it on rustendo.network, then restart the game |
| `RUS-102` | The account is suspended | Contact the server's staff |
| `RUS-103` | The sign-in has expired or was revoked | Sign out, then sign in again |
| `RUS-104` | The server did not answer | Check the connection and **Check server status** |
| `RUS-105` | The sign-in lacks a permission the game needs | Sign out, sign in again and allow all |
| `RUS-199` | Any other refusal; the server's reason follows | Send your log if it goes on |
| `RUS-201` | Island Backups need a linked Discord account | Link Discord on rustendo.network (Settings); online play works without it |
