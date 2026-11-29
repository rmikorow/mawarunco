//! Minimal STUN client (RFC 5389 Binding Request) to learn the public address of a UDP socket.
//!
//! Routers with carrier-grade NAT or DS-Lite give a UDP socket another public port than its local one,
//! so the lobby cannot simply pass the local port on. Each game asks public STUN servers which address
//! they see and tells the lobby that one. Two servers also show whether the router picks a new port per
//! destination ("symmetric" NAT): then hole punching cannot reach this side, only the other side's packets
//! to it can (or a port forwarding).
//!
//! The requests go out on the game's own socket, so the answer is the mapping the other player will reach.

use std::collections::hash_map::RandomState;
use std::hash::{BuildHasher, Hasher};
use std::net::{IpAddr, Ipv4Addr, SocketAddr, ToSocketAddrs, UdpSocket};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

/// Public STUN servers (they only see the request and answer with the address they see).
pub const SERVERS: &[&str] = &["stun.cloudflare.com:3478", "stun.l.google.com:19302"];

const COOKIE: u32 = 0x2112_A442;
const BINDING_REQUEST: u16 = 0x0001;
const BINDING_SUCCESS: u16 = 0x0101;
const ATTR_MAPPED_ADDRESS: u16 = 0x0001;
const ATTR_XOR_MAPPED_ADDRESS: u16 = 0x0020;

/// A random transaction id (std's hasher seeds are random per process and per RandomState).
pub fn transaction_id() -> [u8; 12] {
    let mut id = [0u8; 12];
    for chunk in id.chunks_mut(8) {
        let mut h = RandomState::new().build_hasher();
        h.write_u128(Instant::now().elapsed().as_nanos());
        let v = h.finish().to_le_bytes();
        chunk.copy_from_slice(&v[..chunk.len()]);
    }
    id
}

pub fn request(txid: &[u8; 12]) -> [u8; 20] {
    let mut p = [0u8; 20];
    p[0..2].copy_from_slice(&BINDING_REQUEST.to_be_bytes());
    // Message length 0 (no attributes).
    p[4..8].copy_from_slice(&COOKIE.to_be_bytes());
    p[8..20].copy_from_slice(txid);
    p
}

/// True for anything that looks like a STUN message (the game's own packets start with other magics).
pub fn is_stun(packet: &[u8]) -> bool {
    packet.len() >= 20 && packet[0] & 0xC0 == 0 && packet[4..8] == COOKIE.to_be_bytes()
}

/// The address from a Binding Success answer to `txid`, None for anything else.
pub fn parse_response(packet: &[u8], txid: &[u8; 12]) -> Option<SocketAddr> {
    if !is_stun(packet) || u16::from_be_bytes([packet[0], packet[1]]) != BINDING_SUCCESS || packet[8..20] != txid[..] {
        return None;
    }
    let len = u16::from_be_bytes([packet[2], packet[3]]) as usize;
    let body = packet.get(20..20 + len)?;
    let mut plain = None;
    let mut i = 0;
    while i + 4 <= body.len() {
        let kind = u16::from_be_bytes([body[i], body[i + 1]]);
        let alen = u16::from_be_bytes([body[i + 2], body[i + 3]]) as usize;
        let value = body.get(i + 4..i + 4 + alen)?;
        // IPv4 only (family 1): the game's sockets are IPv4.
        if value.len() >= 8 && value[1] == 1 {
            let port = u16::from_be_bytes([value[2], value[3]]);
            let ip = [value[4], value[5], value[6], value[7]];
            if kind == ATTR_XOR_MAPPED_ADDRESS {
                let c = COOKIE.to_be_bytes();
                let port = port ^ (COOKIE >> 16) as u16;
                let ip = Ipv4Addr::new(ip[0] ^ c[0], ip[1] ^ c[1], ip[2] ^ c[2], ip[3] ^ c[3]);
                return Some(SocketAddr::new(IpAddr::V4(ip), port));
            }
            if kind == ATTR_MAPPED_ADDRESS {
                plain = Some(SocketAddr::new(IpAddr::V4(Ipv4Addr::from(ip)), port));
            }
        }
        i += 4 + alen.div_ceil(4) * 4; // attributes are padded to 4 bytes
    }
    plain
}

/// IPv4 addresses of the servers (blocking DNS lookups).
pub fn resolve_servers(servers: &[&str]) -> Vec<SocketAddr> {
    servers
        .iter()
        .filter_map(|s| s.to_socket_addrs().ok()?.find(|a| a.is_ipv4()))
        .collect()
}

/// What the servers answered.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Mapping {
    /// The public address the first answering server saw.
    pub public: Option<SocketAddr>,
    /// Some(true) if two servers saw different ports (symmetric NAT), None while fewer than two answered.
    pub symmetric: Option<bool>,
}

fn mapping_of(answers: &[(SocketAddr, SocketAddr)]) -> Mapping {
    Mapping {
        public: answers.first().map(|a| a.1),
        symmetric: (answers.len() >= 2).then(|| answers.iter().any(|a| a.1 != answers[0].1)),
    }
}

/// STUN on a socket that is also used for other packets: the caller sends with `poll` and hands every
/// received packet to `handle` first. Keeps asking (also keeps the router's mapping alive while a host
/// waits for a joiner).
pub struct StunClient {
    servers: Arc<Mutex<Option<Vec<SocketAddr>>>>,
    txid: [u8; 12],
    answers: Vec<(SocketAddr, SocketAddr)>,
    last_sent: Option<Instant>,
    tries: u32,
}

/// Interval of the requests once both servers answered (keeps the NAT mapping alive).
const REFRESH: Duration = Duration::from_secs(15);
/// Interval while waiting for answers, and how many such tries before falling back to REFRESH.
const RETRY: Duration = Duration::from_millis(700);
const MAX_RETRIES: u32 = 8;

impl StunClient {
    /// Starts the DNS lookups in the background (they can take a moment and must not block a frame).
    pub fn start(servers: &'static [&'static str]) -> Self {
        let shared = Arc::new(Mutex::new(None));
        let fill = shared.clone();
        let _ = std::thread::Builder::new().name("stun-dns".into()).spawn(move || {
            let addrs = resolve_servers(servers);
            if let Ok(mut s) = fill.lock() {
                *s = Some(addrs);
            }
        });
        Self { servers: shared, txid: transaction_id(), answers: Vec::new(), last_sent: None, tries: 0 }
    }

    /// For tests: fixed server addresses.
    #[cfg(test)]
    pub fn with_servers(addrs: Vec<SocketAddr>) -> Self {
        Self {
            servers: Arc::new(Mutex::new(Some(addrs))),
            txid: transaction_id(),
            answers: Vec::new(),
            last_sent: None,
            tries: 0,
        }
    }

    fn server_list(&self) -> Vec<SocketAddr> {
        self.servers.lock().ok().and_then(|s| s.clone()).unwrap_or_default()
    }

    /// Sends the requests when due.
    pub fn poll(&mut self, socket: &UdpSocket) {
        let servers = self.server_list();
        if servers.is_empty() {
            return;
        }
        let complete = self.answers.len() >= servers.len();
        let interval = if complete || self.tries >= MAX_RETRIES { REFRESH } else { RETRY };
        let now = Instant::now();
        if self.last_sent.is_some_and(|t| now.duration_since(t) < interval) {
            return;
        }
        self.last_sent = Some(now);
        self.tries += 1;
        let packet = request(&self.txid);
        for s in &servers {
            let _ = socket.send_to(&packet, s);
        }
    }

    /// True if the packet was a STUN answer (consumed).
    pub fn handle(&mut self, src: SocketAddr, packet: &[u8]) -> bool {
        if !is_stun(packet) {
            return false;
        }
        if let Some(mapped) = parse_response(packet, &self.txid) {
            if let Some(entry) = self.answers.iter_mut().find(|a| a.0 == src) {
                entry.1 = mapped;
            } else if self.server_list().contains(&src) {
                self.answers.push((src, mapped));
            }
        }
        true
    }

    pub fn mapping(&self) -> Mapping {
        mapping_of(&self.answers)
    }
}

/// Asks the servers once from `socket` (blocking, at most `timeout`), for a socket that nothing else reads.
pub fn probe(socket: &UdpSocket, servers: &[SocketAddr], timeout: Duration) -> Mapping {
    let txid = transaction_id();
    let packet = request(&txid);
    let start = Instant::now();
    let mut answers: Vec<(SocketAddr, SocketAddr)> = Vec::new();
    let mut last_sent: Option<Instant> = None;
    let mut buf = [0u8; 576];
    let _ = socket.set_read_timeout(Some(Duration::from_millis(50)));
    while start.elapsed() < timeout && answers.len() < servers.len() {
        if last_sent.is_none_or(|t| t.elapsed() >= Duration::from_millis(300)) {
            last_sent = Some(Instant::now());
            for s in servers {
                if !answers.iter().any(|a| a.0 == *s) {
                    let _ = socket.send_to(&packet, s);
                }
            }
        }
        if let Ok((n, src)) = socket.recv_from(&mut buf) {
            if servers.contains(&src) && !answers.iter().any(|a| a.0 == src) {
                if let Some(mapped) = parse_response(&buf[..n], &txid) {
                    answers.push((src, mapped));
                }
            }
        }
    }
    mapping_of(&answers)
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A fake STUN server: answers Binding Requests with the XOR-MAPPED-ADDRESS of the sender, with its
    /// port shifted by `port_shift` (to imitate a router).
    pub fn fake_server(port_shift: u16) -> SocketAddr {
        let s = UdpSocket::bind("127.0.0.1:0").unwrap();
        let addr = s.local_addr().unwrap();
        std::thread::spawn(move || {
            let mut buf = [0u8; 576];
            while let Ok((n, src)) = s.recv_from(&mut buf) {
                if n < 20 || buf[0..2] != BINDING_REQUEST.to_be_bytes() {
                    continue;
                }
                let mut p = vec![0u8; 20];
                p[0..2].copy_from_slice(&BINDING_SUCCESS.to_be_bytes());
                p[2..4].copy_from_slice(&12u16.to_be_bytes());
                p[4..20].copy_from_slice(&buf[4..20]);
                let port = (src.port().wrapping_add(port_shift)) ^ (COOKIE >> 16) as u16;
                let IpAddr::V4(ip) = src.ip() else { continue };
                let c = COOKIE.to_be_bytes();
                let o = ip.octets();
                p.extend_from_slice(&ATTR_XOR_MAPPED_ADDRESS.to_be_bytes());
                p.extend_from_slice(&8u16.to_be_bytes());
                p.extend_from_slice(&[0, 1]);
                p.extend_from_slice(&port.to_be_bytes());
                p.extend_from_slice(&[o[0] ^ c[0], o[1] ^ c[1], o[2] ^ c[2], o[3] ^ c[3]]);
                let _ = s.send_to(&p, src);
            }
        });
        addr
    }

    #[test]
    fn probe_reads_the_mapped_address_and_detects_symmetric_nat() {
        let a = fake_server(0);
        let b = fake_server(0);
        let sock = UdpSocket::bind("127.0.0.1:0").unwrap();
        let m = probe(&sock, &[a, b], Duration::from_secs(2));
        assert_eq!(m.public, Some(sock.local_addr().unwrap()));
        assert_eq!(m.symmetric, Some(false));

        let c = fake_server(7);
        let m = probe(&sock, &[a, c], Duration::from_secs(2));
        assert_eq!(m.symmetric, Some(true));
    }

    #[test]
    fn client_on_a_shared_socket() {
        let a = fake_server(100);
        let sock = UdpSocket::bind("127.0.0.1:0").unwrap();
        sock.set_nonblocking(true).unwrap();
        let mut c = StunClient::with_servers(vec![a]);
        let start = Instant::now();
        let mut buf = [0u8; 576];
        while c.mapping().public.is_none() && start.elapsed() < Duration::from_secs(2) {
            c.poll(&sock);
            if let Ok((n, src)) = sock.recv_from(&mut buf) {
                assert!(c.handle(src, &buf[..n]));
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        let local = sock.local_addr().unwrap();
        assert_eq!(c.mapping().public, Some(SocketAddr::new(local.ip(), local.port() + 100)));
        assert!(!c.handle(a, b"FUCH\x01not stun at all.."));
    }
}
