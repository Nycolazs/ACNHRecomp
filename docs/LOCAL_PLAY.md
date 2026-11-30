# Local play over the local network

Goal: the airport's **local play** (visiting another island, receiving visitors, up to 8 players) between computers
running Project Dodo, and with a Switch running [ldn_mitm](https://github.com/spacemeowx2/ldn_mitm) (spacemeowx2, GPLv2) on
the same network. The runtime speaks ldn_mitm's LAN protocol, reimplemented from its description (no code taken).
Nintendo's online servers are never contacted.

It works in either network mode, next to Nextendo Online: only `online.enabled=1` turns it on. For Dodo Codes and
Search for a friend on Nextendo Network, see [NEXTENDO.md](NEXTENDO.md).

On the Switch, local play is `nn::ldn` (a wireless network between consoles, no router) carrying the game's own
traffic (Pia) over UDP. The game calls both as APIs the runtime implements by name (`runtime/src/hle_ldn.cpp`,
`runtime/src/hle_vsock.cpp`). As with ldn_mitm, the LDN network becomes the local network: each node's address is its
real one, and the game's UDP goes straight between them.

## How to play

In the launcher or the game's settings (F1), page **Online**, turn local play on (in either network mode). It can be
changed while the game runs: it is read when you next talk to Orville, and held until that session ends.

- **On the same network** (or a virtual LAN that forwards broadcasts: ZeroTier, Hamachi): nothing else. The host opens
  the airport, the others ask Orville to travel by Local Play and the island is listed. A Switch with ldn_mitm on works
  the same, as host or visitor (same game version).
- **A virtual LAN without broadcasts** (Tailscale): the visitor types the host's virtual LAN address under "Friend's
  address" (the address the virtual LAN's app shows, such as Tailscale's 100.x.y.z: the Online page shows the
  computer's address on the local network, which a virtual LAN may not reach). Nothing else to set: the host answers each search with
  its address towards the one asking (the virtual LAN's, not the home network's), and keeps the address the first
  visitor connected to. A host that has a friend's address set too starts with its address towards it, so the game
  has the virtual LAN's address from the start. Over the internet without a virtual LAN: not possible, as with ldn_mitm.

UDP and TCP port 11452 and the game's UDP port must be allowed by the firewall (Windows asks the first time, for one kind
of network: a virtual LAN's adapter may be a Public network, `Get-NetConnectionProfile` in PowerShell, which then needs
Project Dodo (`acnh.exe`) allowed on public networks too, in Windows Security > Firewall > Allow an app). Only
private, link-local, CGNAT (Tailscale) and loopback addresses get an answer to a search, and the game's sockets only take
datagrams from the nodes of the network it is in, so an open port on a public network does not let strangers in.

## How it works

ldn_mitm's protocol (`ldn_net.h`): a 12-byte header (magic `0x11451400`, type, compressed flag, length, decompressed
length), types Scan, ScanResp, Connect, SyncNetwork; bodies are a `NetworkInfo` (0x480) or a `NodeInfo` (0x40), and may
come compressed (a zero byte, then how many more zeros). This side sends them uncompressed, which ldn_mitm accepts.

| File | What it does |
|---|---|
| `hle_ldn.cpp` | `nn::ldn`, what the game calls: states, the `NetworkInfo`, the setting held for a session |
| `hle_vsock.cpp` | `nn::socket` on that network: each game socket is a real UDP socket at its port; a broadcast (255.255.255.255, or the network's from any address and mask the game was given) goes to each node by unicast |
| `ldn_link.cpp` | UDP 11452 (Scan to the broadcast and the given addresses, ScanResp), the host's TCP 11452, a station's connection |
| `ldn_lan.cpp` | This computer's address, and the test of a friend's address. Also used by the launcher |
| `ldn_net.h` | Sockets and the protocol's packets |

Variables: `NX_LDN=1` forces it on, `NX_LDN_JOIN=host[:port],...` (addresses to scan besides the broadcast),
`NX_LDN_IP=a.b.c.d` (the address to use and bind to). Two copies on one PC: `NX_LDN_IP=127.0.0.1` for the first, and
`NX_LDN_IP=127.0.0.2` with `NX_LDN_JOIN=127.0.0.1` for the second (both need `NX_LDN_IP`: a copy bound to every address
holds the port on 127.0.0.2 too on Linux; on macOS add 127.0.0.2 first, `sudo ifconfig lo0 alias 127.0.0.2`). Lines
starting with `ldn:` and `vsock:` in the log show the calls, and the link's steps: `ldn: address test:` (the Online
page's test: where it went, from which local address, the answer or none), `ldn: Scan to` (a station's search: each
address, the local address it left from, the answers), `ldn: Scan from` (a host: each search answered or why not),
`ldn: TCP` (connections, with the error when one fails). A search's packets that leave from the home network's address
instead of the virtual LAN's (100.x on Tailscale) do not go through the virtual LAN. The game's traffic: `ldn:
GetIpv4Address ... mask` (what the game is told, when it changes), `vsock: SendTo(fd, n bytes) to` (the first few to
each address: broadcast or not, where it went, a send's error), `vsock: n bytes from` (the first few from each address:
queued for the game, or dropped and why), `vsock: RecvFrom` (the first few the game read from each address), `vsock:
receive error`.

Known: one copy per address, as with ldn_mitm (ports 11452 and the game's are fixed). The subnet mask given to the game
is /24, /10 for Tailscale's 100.64/10, widened until it holds every node (on a virtual LAN the nodes need not share a
/24, which they always do on a real one). A visitor whose player id is already on the island does not see it (the
game's own check, seen with copies of one save).

The first version (a relay over TCP, UPnP, play over the internet) followed [MHGURecomp](https://github.com/morerokk/MHGURecomp)
by morerokk (MIT), `runtime/net/ldn.c` and `vsock.c`, which proved the approach and its `NetworkInfo` layout.

## Structures (from the calls; sizes per the SDK headers' layout as reimplemented elsewhere)

- `NetworkConfig` 0x20: intent id (local communication id u64, scene id u16), channel u16, node count max u8,
  local communication version u16.
- `SecurityConfig` 0x44: security mode u16, passphrase size u16, passphrase (0x40).
- `UserConfig` 0x30: user name (0x21, UTF-8).
- `ScanFilter` 0x60, `NetworkInfo` 0x480 (network id, common info with the SSID, then the LDN part: nodes (8 x 0x40,
  IPv4, MAC, name), advertise data up to 0x180 bytes).
