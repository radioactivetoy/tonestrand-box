use std::collections::VecDeque;
use std::ffi::CString;
use std::os::raw::{c_char, c_int};
use std::sync::{Mutex, OnceLock};
use std::thread;
use std::time::Duration;

use esp_idf_sys as _;

use serde_json::{json, Value};

mod ffi {
    use std::os::raw::c_char;

    extern "C" {
        pub fn tonerelay_start();
        pub fn helix_usb_present() -> bool;
        pub fn helix_usb_pid() -> u16;
        pub fn helix_usb_stats(
            drops: *mut u32,
            in_ok: *mut u32,
            tx_ok: *mut u32,
            last_n: *mut i32,
            last_st: *mut i32,
            parked: *mut u32,
            queued: *mut u32,
        );
        pub fn tonerelay_wifi_scan_json(buf: *mut c_char, len: usize) -> i32;
        pub fn tonerelay_wifi_scan_last_json(buf: *mut c_char, len: usize) -> i32;
        pub fn tonerelay_wifi_join(ssid: *const c_char, pass: *const c_char) -> i32;
        pub fn tonerelay_wifi_ap_password(pass: *const c_char) -> i32;
        pub fn tonerelay_wifi_status_json(buf: *mut c_char, len: usize) -> i32;
        pub fn tonerelay_wifi_forget() -> i32;
        pub fn tonerelay_wifi_forget_one(ssid: *const c_char) -> i32;
        pub fn tonerelay_wifi_setup_required() -> bool;
        pub fn tonerelay_wifi_ap_secured() -> bool;
        pub fn tonerelay_wifi_sta_configured() -> bool;
        pub fn tonerelay_wifi_sta_up() -> bool;
    }
}

/// What this part of the firmware does: the box's small command set (`POST /api/cmd`, `/ws`): `ping`, `info` and the Wi-Fi setup operations.
/// The pedal is not spoken to from here; ToneStrand does that over `/raw` (see `firmware/docs/raw-relay-protocol.md`).
const OPS: [&str; 8] = [
    "ping", "info", "wifi_scan", "wifi_scan_last", "wifi_join", "wifi_ap_password", "wifi_status", "wifi_forget",
];

fn handle(mut cmd: Value) -> Value {
    let id = cmd.get("id").cloned();
    if let Some(obj) = cmd.as_object_mut() {
        obj.remove("id");
    }
    let op = cmd.get("op").and_then(Value::as_str).unwrap_or("");
    let mut reply = match op {
        "wifi_scan" => wifi_scan(),
        "wifi_scan_last" => wifi_scan_last(),
        "wifi_join" => wifi_join(&cmd),
        "wifi_ap_password" => wifi_ap_password(&cmd),
        "wifi_status" => wifi_status(),
        "wifi_forget" => wifi_forget(&cmd),
        "ping" => json!({"ok": true, "op": "ping", "pong": true}),
        "info" => info(),
        _ => json!({"ok": false, "op": cmd.get("op"), "error": "unknown op"}),
    };
    if let Some(id) = id {
        reply["id"] = id;
    }
    reply
}

fn info() -> Value {
    let present = unsafe { ffi::helix_usb_present() };
    let mut body = json!({
        "ok": true,
        "op": "info",
        "usb": false,
        "present": present,
        "vid": "0e41",
        "pid": format!("{:04x}", unsafe { ffi::helix_usb_pid() }),
        "product": "HELIX",
        "ops": OPS,
        "note": if present {
            "ESP32-P4 ToneRelay"
        } else {
            "ESP32-P4 ToneRelay; Helix not connected"
        },
    });
    decorate(&mut body);
    let trace: Vec<String> = traces()
        .lock()
        .unwrap_or_else(|e| e.into_inner())
        .iter()
        .cloned()
        .collect();
    body["trace"] = json!(trace);
    let mut drops = 0u32;
    let mut in_ok = 0u32;
    let mut tx_ok = 0u32;
    let mut last_n = 0i32;
    let mut last_st = 0i32;
    let mut parked = 0u32;
    let mut queued = 0u32;
    unsafe {
        ffi::helix_usb_stats(
            &mut drops,
            &mut in_ok,
            &mut tx_ok,
            &mut last_n,
            &mut last_st,
            &mut parked,
            &mut queued,
        );
    }
    body["usb_stats"] = json!({
        "drops": drops,
        "in_ok": in_ok,
        "tx_ok": tx_ok,
        "parked": parked,
        "queued": queued,
        "last_in_n": last_n,
        "last_in_status": last_st,
    });
    body
}

fn decorate(body: &mut Value) {
    body["platform"] = json!("esp32-p4");
    body["setup_required"] = json!(unsafe { ffi::tonerelay_wifi_setup_required() });
    body["ap_secured"] = json!(unsafe { ffi::tonerelay_wifi_ap_secured() });
    body["sta_configured"] = json!(unsafe { ffi::tonerelay_wifi_sta_configured() });
    body["wifi_sta"] = json!(unsafe { ffi::tonerelay_wifi_sta_up() });
    let wifi = wifi_status();
    if let Some(obj) = wifi.as_object() {
        body["wifi"] = json!({
            "sta": obj.get("sta"),
            "ssid": obj.get("ssid"),
            "ip": obj.get("ip"),
            "ap": obj.get("ap"),
            "ap_ip": obj.get("ap_ip"),
            "mdns": obj.get("mdns"),
            "ap_secured": obj.get("ap_secured"),
            "sta_configured": obj.get("sta_configured"),
        });
    }
}

fn cstr_json(fill: impl Fn(*mut c_char, usize) -> i32, cap: usize) -> Value {
    let mut buf = vec![0u8; cap];
    let n = fill(buf.as_mut_ptr() as *mut c_char, buf.len());
    if n <= 0 {
        return json!({"ok": false, "error": "wifi status failed"});
    }
    let n = (n as usize).min(buf.len().saturating_sub(1));
    serde_json::from_slice(&buf[..n])
        .unwrap_or_else(|e| json!({"ok": false, "error": e.to_string()}))
}

fn wifi_scan_last() -> Value {
    cstr_json(|p, n| unsafe { ffi::tonerelay_wifi_scan_last_json(p, n) }, 4096)
}

fn wifi_scan() -> Value {
    cstr_json(|p, n| unsafe { ffi::tonerelay_wifi_scan_json(p, n) }, 4096)
}

fn wifi_status() -> Value {
    cstr_json(
        |p, n| unsafe { ffi::tonerelay_wifi_status_json(p, n) },
        1024,
    )
}

fn wifi_ap_password(cmd: &Value) -> Value {
    let Some(pass) = cmd.get("password").and_then(Value::as_str) else {
        return json!({"ok": false, "op": "wifi_ap_password", "error": "password required"});
    };
    if pass.len() < 8 || pass.len() > 63 {
        return json!({
            "ok": false,
            "op": "wifi_ap_password",
            "error": "password must be 8-63 characters"
        });
    }
    let pass_c = match CString::new(pass) {
        Ok(s) => s,
        Err(_) => {
            return json!({"ok": false, "op": "wifi_ap_password", "error": "password invalid"})
        }
    };
    let rc = unsafe { ffi::tonerelay_wifi_ap_password(pass_c.as_ptr()) };
    if rc == 0 {
        json!({"ok": true, "op": "wifi_ap_password"})
    } else {
        json!({"ok": false, "op": "wifi_ap_password", "error": "could not set password"})
    }
}

/// `{"op":"wifi_forget"}` forgets every saved network; with `"ssid"` it forgets that one.
fn wifi_forget(cmd: &Value) -> Value {
    let Some(ssid) = cmd.get("ssid").and_then(Value::as_str) else {
        unsafe {
            ffi::tonerelay_wifi_forget();
        }
        return json!({"ok": true, "op": "wifi_forget"});
    };
    let Ok(ssid_c) = CString::new(ssid) else {
        return json!({"ok": false, "op": "wifi_forget", "error": "ssid invalid"});
    };
    match unsafe { ffi::tonerelay_wifi_forget_one(ssid_c.as_ptr()) } {
        0 => json!({"ok": true, "op": "wifi_forget", "found": true}),
        1 => json!({"ok": true, "op": "wifi_forget", "found": false}),
        _ => json!({"ok": false, "op": "wifi_forget", "error": "could not forget that network"}),
    }
}

fn wifi_join(cmd: &Value) -> Value {
    let Some(ssid) = cmd.get("ssid").and_then(Value::as_str) else {
        return json!({"ok": false, "op": "wifi_join", "error": "ssid required"});
    };
    if ssid.is_empty() || ssid.len() > 32 {
        return json!({"ok": false, "op": "wifi_join", "error": "ssid must be 1-32 bytes"});
    }
    let pass = cmd
        .get("password")
        .or_else(|| cmd.get("pass"))
        .and_then(Value::as_str)
        .unwrap_or("");
    if pass.len() > 64 {
        return json!({"ok": false, "op": "wifi_join", "error": "password too long"});
    }
    let ssid_c = match CString::new(ssid) {
        Ok(s) => s,
        Err(_) => return json!({"ok": false, "op": "wifi_join", "error": "ssid invalid"}),
    };
    let pass_c = match CString::new(pass) {
        Ok(s) => s,
        Err(_) => return json!({"ok": false, "op": "wifi_join", "error": "password invalid"}),
    };
    log(&format!("wifi join ssid={ssid}"));
    let rc = unsafe { ffi::tonerelay_wifi_join(ssid_c.as_ptr(), pass_c.as_ptr()) };
    if rc == 0 {
        json!({"ok": true, "op": "wifi_join", "ssid": ssid})
    } else {
        json!({"ok": false, "op": "wifi_join", "error": "join failed"})
    }
}


fn traces() -> &'static Mutex<VecDeque<String>> {
    static T: OnceLock<Mutex<VecDeque<String>>> = OnceLock::new();
    T.get_or_init(|| Mutex::new(VecDeque::with_capacity(48)))
}

fn log(msg: &str) {
    eprintln!("[tonerelay] {msg}");
    let _ = std::io::Write::flush(&mut std::io::stderr());
    let mut q = traces().lock().unwrap_or_else(|e| e.into_inner());
    if q.len() >= 48 {
        q.pop_front();
    }
    q.push_back(msg.to_string());
}

/// A reply as a C string for the C side to send and free with `hxbridge_free`. `serde_json` writes a NUL inside a string as `\u0000`, so a
/// reply has no NUL byte of its own and the text moves into the `CString` as it is: no second copy of a reply that can be hundreds of KB.
/// The NUL filter only runs when one is there.
fn into_c_string(text: String) -> *mut c_char {
    match CString::new(text) {
        Ok(c) => c.into_raw(),
        Err(e) => {
            let mut bytes = e.into_vec();
            bytes.retain(|b| *b != 0);
            CString::new(bytes).unwrap_or_default().into_raw()
        }
    }
}

/// What a request with no token may do (http.c decides who is who and calls `hxbridge_handle_limited_json`).
#[derive(Debug, PartialEq, Eq)]
enum Limited {
    Allow,
    /// The box's own network is still open: set its password before anything else.
    NeedApPassword,
    Deny,
}

/// `ping` and `wifi_status` read nothing private and answer anyone. The Wi-Fi setup operations answer only to a device on the
/// box's own network, and only once that network has a password, except `wifi_ap_password` itself (the first step of setup).
/// Everything else, the pedal operations included, needs the token.
fn limited_op(op: &str, on_setup_network: bool, ap_secured: bool) -> Limited {
    match op {
        "ping" | "wifi_status" => Limited::Allow,
        "wifi_ap_password" if on_setup_network => Limited::Allow,
        "wifi_scan" | "wifi_scan_last" | "wifi_join" | "wifi_forget" if on_setup_network => {
            if ap_secured {
                Limited::Allow
            } else {
                Limited::NeedApPassword
            }
        }
        _ => Limited::Deny,
    }
}

/// `POST /api/cmd` from a client with no token. `on_setup_network`: the request came in on the box's own Wi-Fi network.
#[no_mangle]
pub extern "C" fn hxbridge_handle_limited_json(
    json: *const c_char,
    json_len: c_int,
    on_setup_network: bool,
) -> *mut c_char {
    let bytes = if json.is_null() || json_len < 0 {
        b"{}"
    } else {
        unsafe { std::slice::from_raw_parts(json as *const u8, json_len as usize) }
    };
    let reply = match serde_json::from_slice::<Value>(bytes) {
        Ok(cmd) => {
            let op = cmd.get("op").and_then(Value::as_str).unwrap_or("");
            let ap_secured = unsafe { ffi::tonerelay_wifi_ap_secured() };
            let mut reply = match limited_op(op, on_setup_network, ap_secured) {
                Limited::Allow => match op {
                    "ping" => json!({"ok": true, "op": "ping", "pong": true}),
                    "wifi_status" => wifi_status(),
                    "wifi_scan" => wifi_scan(),
                    "wifi_scan_last" => wifi_scan_last(),
                    "wifi_join" => wifi_join(&cmd),
                    "wifi_forget" => wifi_forget(&cmd),
                    _ => wifi_ap_password(&cmd),
                },
                Limited::NeedApPassword => {
                    json!({"ok": false, "op": op, "error": "set_ap_password_first"})
                }
                Limited::Deny => json!({"ok": false, "op": op, "error": "unauthorized"}),
            };
            if let Some(id) = cmd.get("id") {
                reply["id"] = id.clone();
            }
            reply
        }
        Err(e) => json!({"ok": false, "error": format!("invalid json: {e}")}),
    };
    into_c_string(reply.to_string())
}

#[cfg(test)]
mod limited_tests {
    use super::{limited_op, Limited};

    #[test]
    fn nothing_but_status_for_a_stranger() {
        for op in ["wifi_scan", "wifi_scan_last", "wifi_join", "wifi_forget", "wifi_ap_password", "set_param", "get_state", "", "info"] {
            assert_eq!(limited_op(op, false, true), Limited::Deny, "{op}");
        }
        assert_eq!(limited_op("wifi_status", false, false), Limited::Allow);
        assert_eq!(limited_op("ping", false, false), Limited::Allow);
    }

    #[test]
    fn open_setup_network_may_only_set_its_password() {
        assert_eq!(limited_op("wifi_ap_password", true, false), Limited::Allow);
        for op in ["wifi_scan", "wifi_scan_last", "wifi_join", "wifi_forget"] {
            assert_eq!(limited_op(op, true, false), Limited::NeedApPassword, "{op}");
        }
    }

    #[test]
    fn secured_setup_network_may_set_up_wifi_but_not_drive_the_pedal() {
        for op in ["wifi_scan", "wifi_join", "wifi_forget", "wifi_ap_password", "ping", "wifi_status"] {
            assert_eq!(limited_op(op, true, true), Limited::Allow, "{op}");
        }
        for op in ["set_param", "save_preset", "import_preset", "delete_favorite", "move_block", "get_state", "info"] {
            assert_eq!(limited_op(op, true, true), Limited::Deny, "{op}");
        }
    }
}

#[no_mangle]
pub extern "C" fn hxbridge_handle_json(json: *const c_char, json_len: c_int) -> *mut c_char {
    let bytes = if json.is_null() || json_len < 0 {
        b"{}"
    } else {
        unsafe { std::slice::from_raw_parts(json as *const u8, json_len as usize) }
    };
    let text = match serde_json::from_slice::<Value>(bytes) {
        Ok(cmd) => handle(cmd).to_string(),
        Err(e) => json!({"ok": false, "error": format!("invalid json: {e}")}).to_string(),
    };
    into_c_string(text)
}

#[no_mangle]
pub extern "C" fn hxbridge_free(p: *mut c_char) {
    if !p.is_null() {
        unsafe {
            drop(CString::from_raw(p));
        }
    }
}

fn main() {
    unsafe {
        ffi::tonerelay_start();
    }
    loop {
        thread::sleep(Duration::from_secs(60));
    }
}
