//! JSON validation at the trust boundary (section 6).
use crate::{
    Meta,
    crypto::{Id, Keys, Sealed},
};
use base64::{Engine, engine::general_purpose::URL_SAFE_NO_PAD as B64};
use serde::Serialize;
use serde_json::{Value, json};

/// One STUN/TURN server. Never log TURN credentials.
#[derive(Clone, Serialize, Default, PartialEq, Eq)]
pub struct IceServer {
    pub urls: Vec<String>,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub username: String,
    #[serde(skip_serializing_if = "String::is_empty")]
    pub credential: String,
}

impl IceServer {
    pub fn new(url: impl Into<String>) -> Self {
        Self {
            urls: vec![url.into()],
            ..Self::default()
        }
    }

    fn parse(value: &Value) -> Option<Self> {
        let urls = value.get("urls")?;
        let entries = match urls {
            Value::String(_) => std::slice::from_ref(urls),
            Value::Array(xs) => xs.as_slice(),
            _ => return None,
        };
        let urls: Vec<_> = entries
            .iter()
            .filter_map(Value::as_str)
            .filter(|s| {
                s.split_once(':').is_some_and(|(scheme, body)| {
                    matches!(scheme, "stun" | "stuns" | "turn" | "turns")
                        && !body.is_empty()
                        && !body.contains(char::is_whitespace)
                })
            })
            .map(str::to_owned)
            .collect();
        if urls.is_empty() {
            return None;
        }
        let field = |k: &str| match value.get(k) {
            None => Some(String::new()),
            Some(v) => v.as_str().map(str::to_owned),
        };
        Some(Self {
            urls,
            username: field("username")?,
            credential: field("credential")?,
        })
    }
}

pub(crate) enum Body {
    Hello([u8; 32]),
    Pake([u8; 32], Vec<u8>),
    Offer(Vec<u8>),
    Answer(Vec<u8>),
    Reject(Vec<u8>),
}

pub(crate) struct Message {
    pub sid: Id,
    pub from: Id,
    pub to: Option<Id>,
    pub body: Body,
}

fn decode<const N: usize>(v: &Value) -> Option<[u8; N]> {
    let raw = v.as_str()?;
    if raw.len() != (N * 8).div_ceil(6) {
        return None;
    }
    B64.decode(raw).ok()?.try_into().ok()
}

impl Message {
    pub fn parse(content: &str) -> Option<Self> {
        let v: Value = serde_json::from_str(content).ok()?;
        if v["v"].as_f64() != Some(1.) {
            return None;
        }
        let sid = decode(&v["sid"])?;
        let from = decode(&v["from"])?;
        let to = match v.get("to") {
            None => None,
            Some(v) => Some(decode(v)?),
        };
        let t = v["t"].as_str()?;
        if t == "hello" {
            if to.is_some() || v.get("c").is_some() {
                return None;
            }
            return Some(Self {
                sid,
                from,
                to,
                body: Body::Hello(decode(&v["Y"])?),
            });
        }
        to?;
        let ct = B64.decode(v["c"].as_str()?).ok()?;
        if ct.len() < 16 || (t != "pake" && v.get("Y").is_some()) {
            return None;
        }
        let body = match t {
            "pake" => Body::Pake(decode(&v["Y"])?, ct),
            "offer" => Body::Offer(ct),
            "answer" => Body::Answer(ct),
            "reject" => Body::Reject(ct),
            _ => return None,
        };
        Some(Self {
            sid,
            from,
            to,
            body,
        })
    }
}

pub(crate) fn hello(sid: Id, from: Id, share: [u8; 32]) -> String {
    json!({"v":1,"t":"hello","sid":B64.encode(sid),"from":B64.encode(from),"Y":B64.encode(share)})
        .to_string()
}

pub(crate) fn sealed(
    sid: Id,
    from: Id,
    to: Id,
    keys: &Keys,
    t: Sealed,
    payload: Value,
    share: Option<[u8; 32]>,
) -> String {
    let ct = keys.seal(t, payload.to_string().as_bytes());
    let mut v = json!({"v":1,"t":t.label(),"sid":B64.encode(sid),"from":B64.encode(from),
        "to":B64.encode(to),"c":B64.encode(ct)});
    if let Some(public) = share {
        v["Y"] = B64.encode(public).into();
    }
    v.to_string()
}

pub(crate) fn with_meta(mut payload: Value, meta: &Option<Meta>) -> Value {
    if let Some(m) = meta {
        payload["meta"] = Value::Object(m.clone());
    }
    payload
}

pub(crate) fn parse_payload(plain: &[u8]) -> Option<Value> {
    let v: Value = serde_json::from_slice(plain).ok()?;
    if !v.is_object() || v.get("meta").is_some_and(|m| !m.is_object()) {
        return None;
    }
    Some(v)
}

pub(crate) fn ice(v: &Value) -> Option<Vec<IceServer>> {
    match v.get("ice") {
        None => Some(vec![]),
        Some(servers) => Some(
            servers
                .as_array()?
                .iter()
                .filter_map(IceServer::parse)
                .collect(),
        ),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn fields() {
        let valid = hello([1; 16], [2; 16], [3; 32]);
        let mut value: Value = serde_json::from_str(&valid).unwrap();
        value["extension"] = json!(false);
        assert!(Message::parse(&value.to_string()).is_some());
        for (key, bad) in [
            ("t", json!("other")),
            ("v", json!(2)),
            ("to", json!(null)),
            ("from", json!(B64.encode([0; 15]))),
            ("sid", json!("AA")),
            ("Y", json!(1)),
        ] {
            let mut v = value.clone();
            v[key] = bad;
            assert!(Message::parse(&v.to_string()).is_none());
        }
        for bad in ["AA==", "AB", "A", "AA\n", "A+", "A/"] {
            assert!(B64.decode(bad).is_err());
        }
        assert!(parse_payload(br#"{"meta":null}"#).is_none());
        assert!(parse_payload(b"[]").is_none());
    }
    #[test]
    fn ice_server_lists() {
        let parsed = ice(&json!({"ice":[{"urls":false},{},{"urls":"stun:x"},
            {"urls":[null,"","turn:y"],"username":"u","credential":"p"}]}))
        .unwrap();
        assert_eq!(parsed.len(), 2);
        assert_eq!(parsed[0].urls, ["stun:x"]);
        assert_eq!(parsed[1].urls, ["turn:y"]);
        assert_eq!(parsed[1].credential, "p");
        assert!(ice(&json!({"ice":42})).is_none());
    }
}
