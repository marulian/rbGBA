# rbgba-rendezvous

Tiny UDP helper that lets rbGBA players behind home routers / mobile hotspots / handheld Wi-Fi
connect to each other with a **6-character room code**, without port forwarding.

It only *introduces* the two players (each learns the other's public UDP endpoint, then both punch a
hole through their NAT). **No game traffic passes through the server**, so it needs almost no bandwidth.

## How it works

1. The host registers a room. The server replies with a code such as `K7QM2X`.
2. A friend enters the code. The server tells the friend the host's public `ip:port`, and tells the
   host the friend's public `ip:port`.
3. Both sides send packets to each other at the same time (hole punching); the normal rbGBA netplay
   handshake then runs directly peer-to-peer.

## Running it

```sh
./rbgba-rendezvous --port 23457            # defaults shown
./rbgba-rendezvous --port 23457 --max-rooms 4096 --ttl 90 --verbose
```

Open UDP port `23457` (or whatever you choose) in your firewall. Any small VPS works. Example systemd unit:

```ini
[Service]
ExecStart=/opt/rbgba/rbgba-rendezvous --port 23457
Restart=always
DynamicUser=yes
```

Then, in rbGBA: **Netplay tab -> Online (room code)** and set *Rendezvous server* to your host name.
Everyone playing together must use the same server.

## Limits

- IPv4 only for now.
- Works with most home routers (endpoint-independent NAT). It cannot punch through *symmetric* NAT /
  carrier-grade NAT (some mobile hotspots); rbGBA then reports that the host could not be reached.
  Use direct IP (with a forwarded port) or a VPN overlay (Tailscale, ZeroTier) in that case.
- Rooms expire after `--ttl` seconds without a host keep-alive and are closed as soon as the lobby fills.
- Join attempts are rate-limited per source IP to make room codes impractical to guess.
- The server sees each player's public IP address (it has to, to introduce them). It stores nothing on disk.

## Building / testing

```sh
cmake -S . -B build -DBUILD_RENDEZVOUS=ON   # builds rbgba-rendezvous and rbgba-rendezvous-test
python3 tools/rbgba-rendezvous/run_test.py build/rbgba-rendezvous build/rbgba-rendezvous-test
```

or directly: `gcc -Iinclude tools/rbgba-rendezvous/main.c src/core/netplay-rendezvous.c -o rbgba-rendezvous`.

The wire protocol is documented in `include/mgba/core/netplay-rendezvous.h`.
