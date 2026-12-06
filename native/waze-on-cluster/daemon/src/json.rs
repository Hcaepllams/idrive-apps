// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Robert Nisipeanu
//! A JSON value as Node's JSON.parse gives it and JSON.stringify writes it:
//! objects keep their keys in insertion order (a key set again keeps its
//! place), an absent value (undefined) is left out of an object, numbers are
//! written as JavaScript writes them, and strings with only the escapes
//! JSON.stringify makes. The files boot recovery shares with every release's
//! JavaScript are read and written through it, so each keeps the fields it
//! does not know.

#[derive(Clone, Debug, PartialEq)]
pub enum Json {
    Undef,
    Null,
    Bool(bool),
    Num(f64),
    Str(String),
    Arr(Vec<Json>),
    Obj(Vec<(String, Json)>),
}

static UNDEF: Json = Json::Undef;

impl Json {
    pub fn obj() -> Json {
        Json::Obj(Vec::new())
    }
    pub fn str(s: &str) -> Json {
        Json::Str(s.to_string())
    }

    /// JSON.parse of text Node read as UTF-8; None on a syntax error.
    pub fn parse(text: &str) -> Option<Json> {
        let mut p = Parser { s: text.as_bytes(), i: 0, depth: 0 };
        let v = p.value()?;
        p.ws();
        if p.i != p.s.len() {
            return None;
        }
        Some(v)
    }

    /// JSON.stringify (no spaces); an absent value gives "".
    pub fn dump(&self) -> String {
        let mut out = String::new();
        if !matches!(self, Json::Undef) {
            dump_to(self, &mut out);
        }
        out
    }

    pub fn is_undef(&self) -> bool {
        matches!(self, Json::Undef)
    }
    pub fn is_obj(&self) -> bool {
        matches!(self, Json::Obj(_))
    }
    /// typeof v === 'object' && v (arrays too)
    pub fn object_like(&self) -> bool {
        matches!(self, Json::Obj(_) | Json::Arr(_))
    }
    pub fn num(&self) -> Option<f64> {
        if let Json::Num(n) = self { Some(*n) } else { None }
    }
    pub fn as_str(&self) -> Option<&str> {
        if let Json::Str(s) = self { Some(s) } else { None }
    }
    /// JavaScript truthiness
    pub fn truthy(&self) -> bool {
        match self {
            Json::Undef | Json::Null => false,
            Json::Bool(b) => *b,
            Json::Num(n) => *n != 0.0 && !n.is_nan(),
            Json::Str(s) => !s.is_empty(),
            _ => true,
        }
    }
    /// v === true
    pub fn is_true(&self) -> bool {
        matches!(self, Json::Bool(true))
    }
    /// a string equal to v (===)
    pub fn str_is(&self, v: &str) -> bool {
        matches!(self, Json::Str(s) if s == v)
    }
    /// a number equal to v (===)
    pub fn num_is(&self, v: f64) -> bool {
        matches!(self, Json::Num(n) if *n == v)
    }
    /// the key's value, absent when there is none (or this is no object)
    pub fn get(&self, k: &str) -> &Json {
        if let Json::Obj(o) = self {
            for (key, v) in o {
                if key == k {
                    return v;
                }
            }
        }
        &UNDEF
    }
    pub fn has(&self, k: &str) -> bool {
        matches!(self, Json::Obj(o) if o.iter().any(|(key, _)| key == k))
    }
    /// obj[k] = v: in place, or appended
    pub fn set(&mut self, k: &str, v: Json) {
        if let Json::Obj(o) = self {
            for (key, val) in o.iter_mut() {
                if key == k {
                    *val = v;
                    return;
                }
            }
            o.push((k.to_string(), v));
        }
    }
    /// Number(v)
    pub fn to_number(&self) -> f64 {
        match self {
            Json::Num(n) => *n,
            Json::Undef => f64::NAN,
            Json::Null => 0.0,
            Json::Bool(b) => *b as i32 as f64,
            _ => crate::sys::js_number_of(&self.js_string()),
        }
    }
    /// String(v), for the few places that concatenate one
    pub fn js_string(&self) -> String {
        match self {
            Json::Undef => "undefined".into(),
            Json::Null => "null".into(),
            Json::Bool(b) => if *b { "true" } else { "false" }.into(),
            Json::Num(n) => js_number(*n),
            Json::Str(s) => s.clone(),
            Json::Arr(a) => a
                .iter()
                .map(|x| if matches!(x, Json::Undef | Json::Null) { String::new() } else { x.js_string() })
                .collect::<Vec<_>>()
                .join(","),
            Json::Obj(_) => "[object Object]".into(),
        }
    }
}

struct Parser<'a> {
    s: &'a [u8],
    i: usize,
    depth: usize,
}

impl<'a> Parser<'a> {
    fn ws(&mut self) {
        while self.i < self.s.len() && matches!(self.s[self.i], b' ' | b'\t' | b'\n' | b'\r') {
            self.i += 1;
        }
    }
    fn lit(&mut self, w: &[u8]) -> bool {
        if self.s[self.i..].starts_with(w) {
            self.i += w.len();
            true
        } else {
            false
        }
    }
    fn hex4(&mut self) -> Option<u32> {
        if self.i + 4 > self.s.len() {
            return None;
        }
        let t = std::str::from_utf8(&self.s[self.i..self.i + 4]).ok()?;
        if !t.bytes().all(|c| c.is_ascii_hexdigit()) {
            return None;
        }
        self.i += 4;
        u32::from_str_radix(t, 16).ok()
    }
    fn string(&mut self) -> Option<String> {
        if self.s.get(self.i) != Some(&b'"') {
            return None;
        }
        self.i += 1;
        let mut out: Vec<u8> = Vec::new();
        loop {
            let c = *self.s.get(self.i)?;
            self.i += 1;
            match c {
                b'"' => return String::from_utf8(out).ok(),
                0..=0x1f => return None,
                b'\\' => {
                    let e = *self.s.get(self.i)?;
                    self.i += 1;
                    match e {
                        b'"' => out.push(b'"'),
                        b'\\' => out.push(b'\\'),
                        b'/' => out.push(b'/'),
                        b'b' => out.push(8),
                        b'f' => out.push(12),
                        b'n' => out.push(b'\n'),
                        b'r' => out.push(b'\r'),
                        b't' => out.push(b'\t'),
                        b'u' => {
                            let v = self.hex4()?;
                            let mut cp = v;
                            if (0xd800..0xdc00).contains(&v) && self.s[self.i..].starts_with(b"\\u") {
                                let save = self.i;
                                self.i += 2;
                                match self.hex4() {
                                    Some(lo) if (0xdc00..0xe000).contains(&lo) => cp = 0x10000 + ((v - 0xd800) << 10) + (lo - 0xdc00),
                                    _ => self.i = save,
                                }
                            }
                            /* a lone surrogate is written to a file as U+FFFD by Node */
                            let ch = char::from_u32(cp).unwrap_or('\u{fffd}');
                            let mut b = [0u8; 4];
                            out.extend_from_slice(ch.encode_utf8(&mut b).as_bytes());
                        }
                        _ => return None,
                    }
                }
                _ => out.push(c),
            }
        }
    }
    fn number(&mut self) -> Option<Json> {
        let b = self.i;
        let digits = |p: &mut Parser| {
            let s = p.i;
            while p.i < p.s.len() && p.s[p.i].is_ascii_digit() {
                p.i += 1;
            }
            p.i > s
        };
        if self.s.get(self.i) == Some(&b'-') {
            self.i += 1;
        }
        match self.s.get(self.i) {
            Some(b'0') => self.i += 1,
            Some(c) if c.is_ascii_digit() => {
                digits(self);
            }
            _ => return None,
        }
        if self.s.get(self.i) == Some(&b'.') {
            self.i += 1;
            if !digits(self) {
                return None;
            }
        }
        if matches!(self.s.get(self.i), Some(b'e') | Some(b'E')) {
            self.i += 1;
            if matches!(self.s.get(self.i), Some(b'+') | Some(b'-')) {
                self.i += 1;
            }
            if !digits(self) {
                return None;
            }
        }
        std::str::from_utf8(&self.s[b..self.i]).ok()?.parse::<f64>().ok().map(Json::Num)
    }
    fn value(&mut self) -> Option<Json> {
        self.depth += 1;
        if self.depth > 512 {
            return None;
        }
        self.ws();
        let c = *self.s.get(self.i)?;
        let v = match c {
            b'{' => {
                self.i += 1;
                let mut o = Json::obj();
                self.ws();
                if self.s.get(self.i) == Some(&b'}') {
                    self.i += 1;
                } else {
                    loop {
                        self.ws();
                        let k = self.string()?;
                        self.ws();
                        if self.s.get(self.i) != Some(&b':') {
                            return None;
                        }
                        self.i += 1;
                        let v = self.value()?;
                        o.set(&k, v);
                        self.ws();
                        match self.s.get(self.i) {
                            Some(b',') => self.i += 1,
                            Some(b'}') => {
                                self.i += 1;
                                break;
                            }
                            _ => return None,
                        }
                    }
                }
                o
            }
            b'[' => {
                self.i += 1;
                let mut a = Vec::new();
                self.ws();
                if self.s.get(self.i) == Some(&b']') {
                    self.i += 1;
                } else {
                    loop {
                        a.push(self.value()?);
                        self.ws();
                        match self.s.get(self.i) {
                            Some(b',') => self.i += 1,
                            Some(b']') => {
                                self.i += 1;
                                break;
                            }
                            _ => return None,
                        }
                    }
                }
                Json::Arr(a)
            }
            b'"' => Json::Str(self.string()?),
            _ if self.lit(b"true") => Json::Bool(true),
            _ if self.lit(b"false") => Json::Bool(false),
            _ if self.lit(b"null") => Json::Null,
            _ => self.number()?,
        };
        self.depth -= 1;
        Some(v)
    }
}

/// Number.prototype.toString of a finite number: integers below 1e21 in
/// full, else the shortest digits that read back as the same value, in
/// JavaScript's exponent form.
pub fn js_number(v: f64) -> String {
    if !v.is_finite() {
        return "null".into();
    }
    if v == 0.0 {
        return "0".into();
    }
    /* below 2^53 every integer is exact, its digits its shortest ones */
    if v.abs() < 9007199254740992.0 && v == v.trunc() {
        return format!("{:.0}", v);
    }
    /* Rust's shortest round-trip digits, laid out as JavaScript lays them out */
    let e = format!("{:e}", v);
    let (mant, exp) = e.split_once('e').unwrap();
    let exp: i32 = exp.parse().unwrap();
    let neg = mant.starts_with('-');
    let digits: String = mant.chars().filter(|c| c.is_ascii_digit()).collect();
    let k = digits.len() as i32;
    let n = exp + 1;
    let body = if k <= n && n <= 21 {
        digits.clone() + &"0".repeat((n - k) as usize)
    } else if 0 < n && n <= 21 {
        format!("{}.{}", &digits[..n as usize], &digits[n as usize..])
    } else if -6 < n && n <= 0 {
        format!("0.{}{}", "0".repeat((-n) as usize), digits)
    } else {
        let m = if k == 1 { digits.clone() } else { format!("{}.{}", &digits[..1], &digits[1..]) };
        format!("{}e{}{}", m, if n >= 1 { "+" } else { "-" }, (n - 1).abs())
    };
    if neg { format!("-{}", body) } else { body }
}

/// JSON.stringify of a string
pub fn json_quote(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 2);
    out.push('"');
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\u{8}' => out.push_str("\\b"),
            '\u{c}' => out.push_str("\\f"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out.push('"');
    out
}

fn dump_to(j: &Json, out: &mut String) {
    match j {
        Json::Undef | Json::Null => out.push_str("null"),
        Json::Bool(b) => out.push_str(if *b { "true" } else { "false" }),
        Json::Num(n) => out.push_str(&js_number(*n)),
        Json::Str(s) => out.push_str(&json_quote(s)),
        Json::Arr(a) => {
            out.push('[');
            for (k, v) in a.iter().enumerate() {
                if k > 0 {
                    out.push(',');
                }
                dump_to(v, out);
            }
            out.push(']');
        }
        Json::Obj(o) => {
            out.push('{');
            let mut first = true;
            for (k, v) in o {
                if v.is_undef() {
                    continue;
                }
                if !first {
                    out.push(',');
                }
                first = false;
                out.push_str(&json_quote(k));
                out.push(':');
                dump_to(v, out);
            }
            out.push('}');
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn numbers_as_javascript_writes_them() {
        for (v, s) in [(1.0, "1"), (1796461100443.0, "1796461100443"), (0.5, "0.5"), (1e21, "1e+21"), (1.5e-7, "1.5e-7"), (123.456, "123.456"),
            (-2.0, "-2"), (0.000001, "0.000001"), (1e-7, "1e-7"), (8589958264.0, "8589958264"), (9007199254740993.0, "9007199254740992"),
            (1152921504606846976.0, "1152921504606847000"), (123456789012345680.0, "123456789012345680"), (1e20, "100000000000000000000"),
            (9.999999999999999e20, "999999999999999900000"), (-4611686018427387904.0, "-4611686018427388000")] {
            assert_eq!(js_number(v), s);
        }
    }
    #[test]
    fn round_trip_keeps_order_and_unknown_fields() {
        let t = r#"{"b":1,"a":{"z":[1,"x",null,true],"y":"é\n"},"c":-0.25}"#;
        let mut j = Json::parse(t).unwrap();
        assert_eq!(j.dump(), t);
        j.set("b", Json::Num(2.0));
        j.set("d", Json::Undef);
        assert_eq!(j.dump(), r#"{"b":2,"a":{"z":[1,"x",null,true],"y":"é\n"},"c":-0.25}"#);
        assert!(Json::parse("{\"a\":1,}").is_none());
        assert_eq!(Json::parse("\"\\ud83d\\udca5\\u0001\"").unwrap().dump(), "\"💥\\u0001\"");
    }
}
