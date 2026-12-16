//! Section 5. CPACE-RISTR255-SHA512 (draft-irtf-cfrg-cpace-21),
//! initiator-responder only. No caller-supplied key, scalar or nonce.
use crate::{Code, Error, PROTOCOL, random};
use chacha20poly1305::{
    ChaCha20Poly1305, KeyInit,
    aead::{Aead, Payload},
};
use curve25519_dalek::{
    ristretto::{CompressedRistretto, RistrettoPoint},
    scalar::Scalar,
    traits::IsIdentity,
};
use hkdf::Hkdf;
use sha2::{Digest, Sha256, Sha512};
use zeroize::Zeroizing;

pub(crate) type Id = [u8; 16];
type Point = [u8; 32];

fn lv(parts: &[&[u8]]) -> Vec<u8> {
    let mut buf = Vec::new();
    for bytes in parts {
        let mut n = bytes.len();
        while n >= 128 {
            buf.push((n as u8 & 0x7f) | 0x80);
            n >>= 7;
        }
        buf.push(n as u8);
        buf.extend_from_slice(bytes);
    }
    buf
}

pub(crate) fn hash(parts: &[&[u8]]) -> String {
    hex::encode(Sha256::digest(lv(parts)))
}

fn generator_input(prs: &[u8], ci: &[u8], sid: &Id) -> Zeroizing<Vec<u8>> {
    let mut input = Zeroizing::new(lv(&[b"CPaceRistretto255", prs]));
    // The first SHA-512 block includes one byte for the padding length.
    let pad = 127usize.saturating_sub(input.len());
    input.extend(lv(&[&[0; 127][..pad], ci, sid]));
    input
}

fn generator(prs: &[u8], ci: &[u8], sid: &Id) -> RistrettoPoint {
    let digest = Sha512::digest(generator_input(prs, ci, sid).as_slice());
    RistrettoPoint::from_uniform_bytes(&digest.into())
}

pub(crate) struct Share {
    secret: Zeroizing<Scalar>,
    pub public: Point,
}

pub(crate) enum Role {
    Joiner,
    Host,
}

impl Share {
    pub fn new(app: &str, code: Code, password: &str, sid: &Id) -> Result<Self, Error> {
        let prs = Zeroizing::new(lv(&[code.as_str().as_bytes(), password.as_bytes()]));
        let ci = lv(&[PROTOCOL.as_bytes(), app.as_bytes()]);
        let secret = loop {
            let mut bytes = Zeroizing::new(random::<32>()?);
            bytes[31] &= 0x0f;
            let s = Scalar::from_bytes_mod_order(*bytes);
            if s != Scalar::ZERO {
                break s;
            }
        };
        Ok(Self::from_secret(&prs, &ci, sid, secret))
    }

    fn from_secret(prs: &[u8], ci: &[u8], sid: &Id, secret: Scalar) -> Self {
        let public = (secret * generator(prs, ci, sid)).compress().to_bytes();
        Self {
            secret: Zeroizing::new(secret),
            public,
        }
    }

    fn shared(&self, peer: Point) -> Option<Zeroizing<Point>> {
        let k = *self.secret * CompressedRistretto(peer).decompress()?;
        (!k.is_identity()).then(|| Zeroizing::new(k.compress().to_bytes()))
    }

    fn isk(&self, role: Role, sid: &Id, peer: Point) -> Option<Zeroizing<[u8; 64]>> {
        let k = self.shared(peer)?;
        let (ya, yb) = match role {
            Role::Joiner => (self.public, peer),
            Role::Host => (peer, self.public),
        };
        let transcript = Zeroizing::new(lv(&[
            b"CPaceRistretto255_ISK",
            sid,
            &*k,
            &ya,
            b"",
            &yb,
            b"",
        ]));
        Some(Zeroizing::new(Sha512::digest(transcript.as_slice()).into()))
    }

    pub fn keys(&self, role: Role, sid: &Id, peer: Point) -> Option<Keys> {
        let isk = self.isk(role, sid, peer)?;
        let hkdf = Hkdf::<Sha256>::new(Some(sid), isk.as_slice());
        let derive = |info: &[u8]| {
            let mut key = Zeroizing::new([0; 32]);
            hkdf.expand(info, key.as_mut_slice())
                .expect("32-byte HKDF output");
            key
        };
        Some(Keys {
            sid: *sid,
            hj: derive(b"atyha/1 host to joiner"),
            jh: derive(b"atyha/1 joiner to host"),
        })
    }
}

pub(crate) struct Keys {
    sid: Id,
    hj: Zeroizing<[u8; 32]>,
    jh: Zeroizing<[u8; 32]>,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum Sealed {
    Pake,
    Offer,
    Answer,
    Reject,
}

impl Sealed {
    pub fn label(self) -> &'static str {
        match self {
            Self::Pake => "pake",
            Self::Offer => "offer",
            Self::Answer => "answer",
            Self::Reject => "reject",
        }
    }
}

impl Keys {
    fn params(&self, t: Sealed) -> (ChaCha20Poly1305, [u8; 12], Vec<u8>) {
        let key = if t == Sealed::Offer {
            &self.jh
        } else {
            &self.hj
        };
        let mut nonce = [0; 12];
        nonce[11] = u8::from(matches!(t, Sealed::Answer | Sealed::Reject));
        let aad = lv(&[PROTOCOL.as_bytes(), t.label().as_bytes(), &self.sid]);
        (ChaCha20Poly1305::new((&**key).into()), nonce, aad)
    }

    // The session caches each ciphertext. It never re-seals on a retry,
    // and the host consumes the answer/reject slot at most once.
    pub fn seal(&self, t: Sealed, plain: &[u8]) -> Vec<u8> {
        let (cipher, nonce, aad) = self.params(t);
        cipher
            .encrypt(
                (&nonce).into(),
                Payload {
                    msg: plain,
                    aad: &aad,
                },
            )
            .expect("application payload fits the ChaCha20-Poly1305 limit")
    }

    pub fn open(&self, t: Sealed, ct: &[u8]) -> Option<Vec<u8>> {
        let (cipher, nonce, aad) = self.params(t);
        cipher
            .decrypt((&nonce).into(), Payload { msg: ct, aad: &aad })
            .ok()
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use base64::{Engine, engine::general_purpose::URL_SAFE_NO_PAD as B64};
    use serde_json::Value;

    fn bytes<const N: usize>(v: &Value) -> [u8; N] {
        hex::decode(v.as_str().unwrap())
            .unwrap()
            .try_into()
            .unwrap()
    }

    #[test]
    fn shared_vectors() {
        let v: Value = serde_json::from_str(include_str!("../../vectors/atyha-v1.json")).unwrap();
        assert_eq!(v["protocol"], PROTOCOL);
        let args: Vec<_> = v["lv_cat"]["args"]
            .as_array()
            .unwrap()
            .iter()
            .map(|x| x.as_str().unwrap().as_bytes())
            .collect();
        assert_eq!(hex::encode(lv(&args)), v["lv_cat"]["hex"]);
        assert_eq!(&lv(&[&[7; 300]])[..2], &[0xac, 2]);
        for case in v["parse"].as_array().unwrap() {
            let code = case["text"].as_str().unwrap().parse::<Code>().ok();
            assert_eq!(code.as_ref().map(Code::as_str), case["canonical"].as_str());
        }
        for c in v["cases"].as_array().unwrap() {
            let app = c["app"].as_str().unwrap();
            let code: Code = c["code"].as_str().unwrap().parse().unwrap();
            let sid = bytes(&c["sid"]);
            assert_eq!(B64.encode(sid), c["sid_b64u"]);
            assert_eq!(code.topic(app).unwrap(), c["topic"]);
            let prs = lv(&[
                code.as_str().as_bytes(),
                c["password"].as_str().unwrap().as_bytes(),
            ]);
            let ci = lv(&[PROTOCOL.as_bytes(), app.as_bytes()]);
            assert_eq!(hex::encode(&prs), c["prs"]);
            assert_eq!(hex::encode(&ci), c["ci"]);
            assert_eq!(
                hex::encode(generator_input(&prs, &ci, &sid).as_slice()),
                c["generator_string"]
            );
            assert_eq!(
                generator(&prs, &ci, &sid).compress().to_bytes(),
                bytes(&c["g"])
            );
            let side = |name: &str| {
                Share::from_secret(
                    &prs,
                    &ci,
                    &sid,
                    Scalar::from_bytes_mod_order(bytes(&c[name])),
                )
            };
            let (a, b) = (side("ya"), side("yb"));
            assert_eq!(a.public, bytes(&c["Ya"]));
            assert_eq!(b.public, bytes(&c["Yb"]));
            assert_eq!(*a.shared(b.public).unwrap(), bytes(&c["K"]));
            assert_eq!(*b.shared(a.public).unwrap(), bytes(&c["K"]));
            assert!(a.shared([0; 32]).is_none());
            assert!(a.shared([0xff; 32]).is_none());
            assert_eq!(
                *a.isk(Role::Joiner, &sid, b.public).unwrap(),
                bytes(&c["ISK"])
            );
            let j = a.keys(Role::Joiner, &sid, b.public).unwrap();
            let h = b.keys(Role::Host, &sid, a.public).unwrap();
            for keys in [&j, &h] {
                assert_eq!(*keys.hj, bytes(&c["k_hj"]));
                assert_eq!(*keys.jh, bytes(&c["k_jh"]));
            }
            for s in c["sealed"].as_array().unwrap() {
                let kind = [Sealed::Pake, Sealed::Offer, Sealed::Answer, Sealed::Reject]
                    .into_iter()
                    .find(|t| t.label() == s["t"])
                    .unwrap();
                let plain = s["plaintext"].as_str().unwrap().as_bytes();
                let ct = j.seal(kind, plain);
                assert_eq!(B64.encode(&ct), s["c_b64u"]);
                assert_eq!(h.open(kind, &ct).as_deref(), Some(plain));
                let (cipher, mut nonce, aad) = j.params(kind);
                assert_eq!(nonce[11] as u64, s["n"].as_u64().unwrap());
                nonce[11] ^= 1;
                assert!(
                    cipher
                        .decrypt(
                            (&nonce).into(),
                            Payload {
                                msg: &ct,
                                aad: &aad
                            }
                        )
                        .is_err()
                );
                for other in [Sealed::Pake, Sealed::Offer, Sealed::Answer, Sealed::Reject] {
                    if other != kind {
                        assert!(h.open(other, &ct).is_none())
                    }
                }
            }
        }
    }
}
