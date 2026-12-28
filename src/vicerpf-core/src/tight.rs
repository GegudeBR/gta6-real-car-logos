//! A zlib stream smaller than the usual encoders make (cheapest path through the matches, several rounds), for
//! the few files that would not fit their archive otherwise. Slow, so worked on in parallel, 128 KB at a time.

use rayon::prelude::*;

const PART: usize = 0x20000;

const LBASE: [u16; 29] = [3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258];
const LBITS: [u8; 29] = [0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0];
const DBASE: [u16; 30] = [1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577];
const DBITS: [u8; 30] = [0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13];
const ORDER: [usize; 19] = [16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15];

/// (length, distance); distance 0: one byte as it is.
type Token = (u16, u16);

fn len_sym(l: usize) -> usize {
    LBASE.partition_point(|&b| b as usize <= l) - 1
}
fn dist_sym(d: usize) -> usize {
    DBASE.partition_point(|&b| b as usize <= d) - 1
}

/// For each place of d[at..end], the matches worth knowing: longer and longer, each at its nearest distance.
fn matches(d: &[u8], at: usize, end: usize) -> Vec<Vec<Token>> {
    let base = at.saturating_sub(32768);
    let d = &d[base..end];
    let at = at - base;
    let mut head = vec![usize::MAX; 1 << 16];
    let mut prev = vec![usize::MAX; d.len()];
    let mut out = vec![Vec::new(); d.len() - at];
    for i in 0..d.len().saturating_sub(2) {
        let h = ((d[i] as usize) << 8 ^ (d[i + 1] as usize) << 4 ^ (d[i + 2] as usize) * 0x9E5) & 0xFFFF;
        let (mut p, mut best, max) = (if i < at { usize::MAX } else { head[h] }, 2, (d.len() - i).min(258));
        while p != usize::MAX && i - p <= 32768 && best < max {
            if d[p + best] == d[i + best] {
                let l = (0..max).take_while(|&k| d[p + k] == d[i + k]).count();
                if l > best {
                    best = l;
                    out[i - at].push((l as u16, (i - p) as u16));
                }
            }
            p = prev[p];
        }
        prev[i] = head[h];
        head[h] = i;
    }
    out
}

/// Code lengths of at most `max` bits (package-merge).
fn lengths(freq: &[u32], max: usize) -> Vec<u8> {
    let mut out = vec![0u8; freq.len()];
    let mut leaves: Vec<(u64, Vec<usize>)> = freq.iter().enumerate().filter(|f| *f.1 > 0).map(|(i, &f)| (f as u64, vec![i])).collect();
    leaves.sort_by_key(|x| x.0);
    if leaves.len() < 2 {
        for l in &leaves {
            out[l.1[0]] = 1;
        }
        return out;
    }
    let mut row = leaves.clone();
    for _ in 1..max {
        let mut next: Vec<(u64, Vec<usize>)> = row.chunks_exact(2).map(|c| (c[0].0 + c[1].0, [&c[0].1[..], &c[1].1[..]].concat())).collect();
        next.extend(leaves.iter().cloned());
        next.sort_by_key(|x| x.0);
        row = next;
    }
    for x in row.iter().take(2 * leaves.len() - 2) {
        for &s in &x.1 {
            out[s] += 1;
        }
    }
    out
}

fn codes(len: &[u8]) -> Vec<u16> {
    let mut next = [0u16; 17];
    for b in 1..16 {
        next[b + 1] = (next[b] + len.iter().filter(|&&l| l as usize == b).count() as u16) << 1;
    }
    len.iter()
        .map(|&l| {
            if l == 0 {
                return 0;
            }
            let c = next[l as usize];
            next[l as usize] += 1;
            c.reverse_bits() >> (16 - l)
        })
        .collect()
}

fn count(d: &[u8], at: usize, t: &[Token]) -> ([u32; 286], [u32; 30]) {
    let (mut l, mut s, mut i) = ([0; 286], [0; 30], at);
    for &(n, dist) in t {
        if dist == 0 {
            l[d[i] as usize] += 1;
        } else {
            l[257 + len_sym(n as usize)] += 1;
            s[dist_sym(dist as usize)] += 1;
        }
        i += n as usize;
    }
    l[256] = 1;
    (l, s)
}

/// The tables of a block, ready to write: symbols (symbol, extra bits, extra value), their code lengths, counts.
struct Tables {
    ll: Vec<u8>,
    dl: Vec<u8>,
    rle: Vec<(usize, u8, u16)>,
    cl: Vec<u8>,
    nl: usize,
    nd: usize,
    nc: usize,
    bits: u64,
}
fn tables(l: &[u32; 286], s: &[u32; 30]) -> Tables {
    let ll = lengths(l, 15);
    let mut s2 = *s;
    if s2.iter().filter(|&&x| x > 0).count() == 0 {
        s2[0] = 1;
    }
    let dl = lengths(&s2, 15);
    let nl = ll.iter().rposition(|&x| x > 0).unwrap().max(256) + 1;
    let nd = dl.iter().rposition(|&x| x > 0).unwrap() + 1;
    let all: Vec<u8> = ll[..nl].iter().chain(&dl[..nd]).copied().collect();
    let (mut rle, mut i) = (Vec::new(), 0);
    while i < all.len() {
        let v = all[i];
        let mut n = all[i..].iter().take_while(|&&x| x == v).count();
        i += n;
        if v != 0 {
            rle.push((v as usize, 0, 0));
            n -= 1;
        }
        while n > 0 {
            if v == 0 && n >= 11 {
                let k = n.min(138);
                rle.push((18, 7, (k - 11) as u16));
                n -= k;
            } else if v == 0 && n >= 3 {
                rle.push((17, 3, (n - 3) as u16));
                n = 0;
            } else if v != 0 && n >= 3 {
                let k = n.min(6);
                rle.push((16, 2, (k - 3) as u16));
                n -= k;
            } else {
                rle.push((v as usize, 0, 0));
                n -= 1;
            }
        }
    }
    let mut c = [0u32; 19];
    for r in &rle {
        c[r.0] += 1;
    }
    if c.iter().filter(|&&x| x > 0).count() == 1 {
        c[if c[0] > 0 { 1 } else { 0 }] = 1;
    }
    let cl = lengths(&c, 7);
    let nc = (4..=19).rev().find(|&n| n == 4 || cl[ORDER[n - 1]] > 0).unwrap();
    let mut bits = 3 + 14 + 3 * nc as u64 + rle.iter().map(|r| cl[r.0] as u64 + r.1 as u64).sum::<u64>();
    for (i, &f) in l.iter().enumerate() {
        bits += f as u64 * (ll[i] as u64 + if i > 256 { LBITS[i - 257] as u64 } else { 0 });
    }
    for (i, &f) in s.iter().enumerate() {
        bits += f as u64 * (dl[i] as u64 + DBITS[i] as u64);
    }
    Tables { ll, dl, rle, cl, nl, nd, nc, bits }
}

/// The cheapest way through d[at..end] at these prices (sixteenths of a bit); `m`: the matches from d[at] on.
fn path(d: &[u8], m: &[Vec<Token>], at: usize, end: usize, lp: &[u32], dp: &[u32]) -> Vec<Token> {
    let lens: Vec<u32> = (0..259).map(|l| if l < 3 { 0 } else { let s = len_sym(l); lp[257 + s] + 16 * LBITS[s] as u32 }).collect();
    let n = end - at;
    let mut cost = vec![u32::MAX; n + 1];
    let mut from: Vec<Token> = vec![(0, 0); n + 1];
    cost[0] = 0;
    for i in 0..n {
        let c = cost[i];
        let x = c + lp[d[at + i] as usize];
        if x < cost[i + 1] {
            cost[i + 1] = x;
            from[i + 1] = (1, 0);
        }
        let mut l = 3;
        for &(len, dist) in &m[i] {
            let s = dist_sym(dist as usize);
            let base = c + dp[s] + 16 * DBITS[s] as u32;
            let top = (len as usize).min(n - i);
            for k in l..=top {
                let x = base + lens[k];
                if x < cost[i + k] {
                    cost[i + k] = x;
                    from[i + k] = (k as u16, dist);
                }
            }
            l = (len as usize + 1).max(l);
        }
    }
    let (mut t, mut i) = (Vec::new(), n);
    while i > 0 {
        t.push(from[i]);
        i -= from[i].0 as usize;
    }
    t.reverse();
    t
}

fn prices(freq: &[u32]) -> Vec<u32> {
    let sum: u32 = freq.iter().sum::<u32>().max(1);
    freq.iter().map(|&f| (((sum as f64 / f.max(1) as f64).log2() * 16.0) as u32 + if f == 0 { 16 } else { 0 }).max(1)).collect()
}

/// A block's best tokens after `rounds` rounds.
fn block(d: &[u8], m: &[Vec<Token>], at: usize, end: usize, first: &[Token], rounds: usize) -> (Vec<Token>, Tables) {
    let (mut l, mut s) = count(d, at, first);
    let mut best = (first.to_vec(), tables(&l, &s));
    for _ in 0..rounds {
        let t = path(d, m, at, end, &prices(&l), &prices(&s));
        let (l2, s2) = count(d, at, &t);
        let b = tables(&l2, &s2);
        let same = (l2, s2) == (l, s);
        (l, s) = (l2, s2);
        if b.bits < best.1.bits {
            best = (t, b);
        }
        if same {
            break;
        }
    }
    best
}

/// Cuts the tokens where separate tables save bits. Gives the ends, in tokens.
fn cuts(d: &[u8], at: usize, t: &[Token], from: usize, out: &mut Vec<usize>, deep: usize) {
    let size = |at: usize, t: &[Token]| { let (l, s) = count(d, at, t); tables(&l, &s).bits };
    if deep > 0 && t.len() > 400 {
        let whole = size(at, t);
        let mut best = (whole, 0, 0);
        let step = (t.len() / 24).max(100);
        let (mut k, mut p) = (0, at);
        while k + step < t.len() {
            p += t[k..k + step].iter().map(|x| x.0 as usize).sum::<usize>();
            k += step;
            let b = size(at, &t[..k]) + size(p, &t[k..]);
            if b < best.0 {
                best = (b, k, p);
            }
        }
        if best.1 > 0 {
            cuts(d, at, &t[..best.1], from, out, deep - 1);
            cuts(d, best.2, &t[best.1..], from + best.1, out, deep - 1);
            return;
        }
    }
    out.push(from + t.len());
}

struct Bits(Vec<u8>, u64, u32);
impl Bits {
    fn put(&mut self, v: u64, n: u32) {
        self.1 |= v << self.2;
        self.2 += n;
        while self.2 >= 8 {
            self.0.push(self.1 as u8);
            self.1 >>= 8;
            self.2 -= 8;
        }
    }
}

/// The blocks of d[at..end]: where each starts, its tokens, its tables.
fn part(d: &[u8], at: usize, end: usize) -> Vec<(usize, Vec<Token>, Tables)> {
    let m = matches(d, at, end);
    let guess = path(d, &m, at, end, &[128; 286], &[80; 30]);
    let (t, _) = block(d, &m, at, end, &guess, 6);
    let mut ends = Vec::new();
    cuts(d, at, &t, 0, &mut ends, 5);
    let (mut a, mut p) = (0, at);
    ends.iter()
        .map(|&e| {
            let q = p + t[a..e].iter().map(|x| x.0 as usize).sum::<usize>();
            let (b, h) = block(d, &m[p - at..], p, q, &t[a..e], 12);
            let r = (p, b, h);
            (a, p) = (e, q);
            r
        })
        .collect()
}

pub fn zlib(d: &[u8]) -> Vec<u8> {
    let mut w = Bits(vec![0x78, 0xDA], 0, 0);
    let all: Vec<_> = (0..d.len().div_ceil(PART)).into_par_iter().map(|k| part(d, k * PART, ((k + 1) * PART).min(d.len()))).collect();
    let n = all.iter().map(|x| x.len()).sum::<usize>();
    if n == 0 {
        w.put(3, 10);
    }
    for (k, (at, b, h)) in all.iter().flatten().enumerate() {
        let (lc, dc, cc) = (codes(&h.ll), codes(&h.dl), codes(&h.cl));
        w.put((k + 1 == n) as u64 | 2 << 1, 3);
        w.put((h.nl - 257) as u64 | ((h.nd - 1) as u64) << 5 | ((h.nc - 4) as u64) << 10, 14);
        for &o in &ORDER[..h.nc] {
            w.put(h.cl[o] as u64, 3);
        }
        for r in &h.rle {
            w.put(cc[r.0] as u64, h.cl[r.0] as u32);
            w.put(r.2 as u64, r.1 as u32);
        }
        let mut i = *at;
        for &(n, dist) in b {
            if dist == 0 {
                w.put(lc[d[i] as usize] as u64, h.ll[d[i] as usize] as u32);
            } else {
                let (s, x) = (len_sym(n as usize), dist_sym(dist as usize));
                w.put(lc[257 + s] as u64, h.ll[257 + s] as u32);
                w.put((n - LBASE[s]) as u64, LBITS[s] as u32);
                w.put(dc[x] as u64, h.dl[x] as u32);
                w.put((dist - DBASE[x]) as u64, DBITS[x] as u32);
            }
            i += n as usize;
        }
        w.put(lc[256] as u64, h.ll[256] as u32);
    }
    if w.2 > 0 {
        w.put(0, 8 - w.2);
    }
    let (mut x, mut y) = (1u32, 0u32);
    for &b in d {
        x = (x + b as u32) % 65521;
        y = (y + x) % 65521;
    }
    w.0.extend_from_slice(&(y << 16 | x).to_be_bytes());
    w.0
}

#[test]
fn reads_back() {
    use std::io::Read;
    let mut r = 1u32;
    for (n, k) in [(0usize, 1u32), (1, 1), (2, 1), (3, 1), (700, 1), (5000, 3), (70000, 7), (PART, 200), (PART + 1, 40), (3 * PART + 77, 256)] {
        let d: Vec<u8> = (0..n).map(|i| { r = r.wrapping_mul(1664525).wrapping_add(1013904223); if i % 900 < 300 { (i / 7) as u8 } else { ((r >> 16) % k) as u8 } }).collect();
        let mut b = Vec::new();
        flate2::read::ZlibDecoder::new(&zlib(&d)[..]).read_to_end(&mut b).unwrap();
        assert!(b == d, "{n} {k}");
    }
}
