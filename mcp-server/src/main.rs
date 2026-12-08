use base64::{engine::general_purpose::URL_SAFE_NO_PAD, Engine as _};
use serde::{Deserialize, Serialize};
use serde_json::{json, Value};
use sha2::{Digest, Sha256};
use std::collections::HashMap;
use std::env;
use std::fs::{self, OpenOptions};
use std::io::Write;
use std::path::{Component, Path, PathBuf};
use std::process::Command;
use std::time::{SystemTime, UNIX_EPOCH};
use tiny_http::{Header, Method, Response, Server, StatusCode};

const MAX_READ_BYTES: usize = 65_536;
const MAX_SEARCH_RESULTS: usize = 50;
const MAX_BODY_BYTES: usize = 2 * 1024 * 1024;
const AUTH_CODE_TTL_SECS: u64 = 120;
const ACCESS_TOKEN_TTL_SECS: u64 = 3600;

#[derive(Deserialize)]
struct JsonRpcRequest {
    #[allow(dead_code)]
    jsonrpc: Option<String>,
    id: Option<Value>,
    method: String,
    #[serde(default)]
    params: Value,
}

#[derive(Serialize)]
struct JsonRpcResponse {
    jsonrpc: &'static str,
    id: Value,
    #[serde(skip_serializing_if = "Option::is_none")]
    result: Option<Value>,
    #[serde(skip_serializing_if = "Option::is_none")]
    error: Option<JsonRpcError>,
}

#[derive(Serialize)]
struct JsonRpcError {
    code: i64,
    message: String,
}

struct AuthCode {
    client_id: String,
    redirect_uri: String,
    code_challenge: String,
    expires_at: u64,
}

struct PendingAuth {
    client_id: String,
    redirect_uri: String,
    code_challenge: String,
    state: Option<String>,
    expires_at: u64,
}

struct OAuthState {
    clients: HashMap<String, Vec<String>>, // client_id -> redirect_uris
    pending: HashMap<String, PendingAuth>, // csrf_nonce -> PendingAuth
    codes: HashMap<String, AuthCode>,      // code -> AuthCode
    tokens: HashMap<String, u64>,          // access_token -> expires_at
}

impl OAuthState {
    fn new() -> Self {
        Self {
            clients: HashMap::new(),
            pending: HashMap::new(),
            codes: HashMap::new(),
            tokens: HashMap::new(),
        }
    }

    fn prune_expired(&mut self, now: u64) {
        self.pending.retain(|_, v| v.expires_at > now);
        self.codes.retain(|_, v| v.expires_at > now);
        self.tokens.retain(|_, &mut exp| exp > now);
    }

    fn is_valid_token(&mut self, token: &str) -> bool {
        let now = now_secs();
        self.tokens.retain(|_, &mut exp| exp > now);
        self.tokens.keys().any(|k| constant_time_eq(k.as_bytes(), token.as_bytes()))
    }
}

struct ServerConfig {
    root: PathBuf,
    bind: String,
    public_url: String,
    passphrase: String,
    static_token: Option<String>,
    allow_write: bool,
    audit_log: Option<PathBuf>,
}

impl ServerConfig {
    fn from_args() -> Result<Self, String> {
        let mut args = env::args().skip(1);
        let mut root_arg: Option<PathBuf> = None;
        let mut bind = "127.0.0.1:8787".to_string();
        let mut public_url = env::var("RAVEN_MCP_PUBLIC_URL").ok().filter(|s| !s.is_empty());
        let mut passphrase = env::var("RAVEN_MCP_PASSPHRASE").ok().filter(|s| !s.is_empty());
        let mut static_token = env::var("RAVEN_MCP_TOKEN").ok().filter(|s| !s.is_empty());
        let mut allow_write = false;
        let mut audit_log: Option<PathBuf> = None;

        while let Some(arg) = args.next() {
            match arg.as_str() {
                "--root" => {
                    let val = args.next().ok_or("--root requires a path")?;
                    root_arg = Some(PathBuf::from(val));
                }
                "--bind" => {
                    bind = args.next().ok_or("--bind requires host:port")?;
                }
                "--public-url" => {
                    public_url = Some(args.next().ok_or("--public-url requires https://...")?);
                }
                "--passphrase" => {
                    passphrase = Some(args.next().ok_or("--passphrase requires a secret")?);
                }
                "--token" => {
                    static_token = Some(args.next().ok_or("--token requires a secret")?);
                }
                "--allow-write" => {
                    allow_write = true;
                }
                "--audit-log" => {
                    let val = args.next().ok_or("--audit-log requires a path")?;
                    audit_log = Some(PathBuf::from(val));
                }
                other => return Err(format!("Unknown argument: {other}")),
            }
        }

        if !bind.starts_with("127.0.0.1:") && !bind.starts_with("[::1]:") && !bind.starts_with("localhost:") {
            return Err(format!(
                "Refusing to bind to non-loopback address '{bind}'. Bind to 127.0.0.1:<port> and expose via Cloudflare Tunnel."
            ));
        }

        let public_url = public_url
            .map(|u| u.trim_end_matches('/').to_string())
            .unwrap_or_else(|| format!("http://{bind}"));

        let passphrase = passphrase.ok_or(
            "Missing OAuth approval passphrase. Set RAVEN_MCP_PASSPHRASE or pass --passphrase <secret>.",
        )?;
        if passphrase.len() < 8 {
            return Err("Passphrase must be at least 8 characters long.".into());
        }

        let raw_root = root_arg.unwrap_or_else(|| env::current_dir().unwrap_or_else(|_| PathBuf::from(".")));
        let root = fs::canonicalize(&raw_root)
            .map_err(|e| format!("Failed to canonicalize root '{}': {e}", raw_root.display()))?;

        if !root.is_dir() {
            return Err(format!("Root '{}' is not a directory", root.display()));
        }

        if audit_log.is_none() {
            if let Ok(local_app_data) = env::var("LOCALAPPDATA") {
                let dir = PathBuf::from(local_app_data).join("RavenX");
                let _ = fs::create_dir_all(&dir);
                audit_log = Some(dir.join("mcp_audit.log"));
            }
        }

        Ok(Self {
            root,
            bind,
            public_url,
            passphrase,
            static_token,
            allow_write,
            audit_log,
        })
    }

    fn check_auth(&self, oauth: &mut OAuthState, auth_header: Option<&str>) -> bool {
        let Some(header) = auth_header else {
            return false;
        };
        let Some(provided) = header.strip_prefix("Bearer ") else {
            return false;
        };
        if let Some(ref static_tok) = self.static_token {
            if constant_time_eq(provided.as_bytes(), static_tok.as_bytes()) {
                return true;
            }
        }
        oauth.is_valid_token(provided)
    }

    fn audit(&self, tool: &str, args: &Value, status: &str) {
        let Some(ref log_path) = self.audit_log else {
            return;
        };
        let ts = now_secs();
        if let Ok(mut file) = OpenOptions::new().create(true).append(true).open(log_path) {
            let _ = writeln!(
                file,
                "{{\"ts\":{ts},\"tool\":{:?},\"status\":{:?},\"args\":{}}}",
                tool, status, args
            );
        }
    }

    fn jail_existing(&self, rel: &str) -> Result<PathBuf, String> {
        let candidate = self.join_checked_relative(rel)?;
        let canonical = fs::canonicalize(&candidate)
            .map_err(|e| format!("Cannot resolve '{}': {e}", rel))?;
        if !canonical.starts_with(&self.root) {
            return Err(format!("Access denied: '{}' escapes project root", rel));
        }
        Self::check_sensitive(&canonical, &self.root)?;
        Ok(canonical)
    }

    fn jail_writable(&self, rel: &str) -> Result<PathBuf, String> {
        if !self.allow_write {
            return Err("write_file is disabled. Restart server with --allow-write to enable edits.".into());
        }
        let candidate = self.join_checked_relative(rel)?;
        let parent = candidate
            .parent()
            .ok_or_else(|| format!("Invalid target path '{}'", rel))?;
        let file_name = candidate
            .file_name()
            .ok_or_else(|| format!("Target '{}' has no file name", rel))?;

        let canonical_parent = fs::canonicalize(parent)
            .map_err(|e| format!("Parent directory for '{}' does not exist: {e}", rel))?;
        if !canonical_parent.starts_with(&self.root) {
            return Err(format!("Access denied: '{}' escapes project root", rel));
        }

        let target = canonical_parent.join(file_name);
        Self::check_sensitive(&target, &self.root)?;

        // Explicit write allowlist: only src/, ui/, config/, or root CMakeLists.txt
        let rel_to_root = target
            .strip_prefix(&self.root)
            .map_err(|_| "Access denied: path outside project root".to_string())?;
        let rel_norm = rel_to_root.to_string_lossy().replace('\\', "/");
        let lower = rel_norm.to_ascii_lowercase();

        let allowed_location = lower == "cmakelists.txt"
            || lower.starts_with("src/")
            || lower.starts_with("ui/")
            || lower.starts_with("config/");
        if !allowed_location {
            return Err(format!(
                "Write denied for '{}'. Writes are only allowed in src/, ui/, config/, or CMakeLists.txt.",
                rel_norm
            ));
        }

        if let Some(ext) = target.extension().and_then(|e| e.to_str()) {
            let ext_lower = ext.to_ascii_lowercase();
            if matches!(ext_lower.as_str(), "exe" | "dll" | "bat" | "cmd" | "ps1" | "vbs" | "msi") {
                return Err(format!("Write denied for executable/script extension '.{}'", ext_lower));
            }
        }
        Ok(target)
    }

    fn join_checked_relative(&self, rel: &str) -> Result<PathBuf, String> {
        let p = Path::new(rel);
        if p.is_absolute() {
            return Err("Absolute paths are not allowed; use paths relative to project root".into());
        }
        for comp in p.components() {
            if matches!(comp, Component::ParentDir | Component::Prefix(_) | Component::RootDir) {
                return Err(format!("Path traversal component not allowed in '{}'", rel));
            }
        }
        Ok(self.root.join(p))
    }

    fn check_sensitive(canonical: &Path, root: &Path) -> Result<(), String> {
        if let Ok(rel) = canonical.strip_prefix(root) {
            for comp in rel.components() {
                if let Component::Normal(seg) = comp {
                    let s = seg.to_string_lossy().to_ascii_lowercase();
                    if s == ".git" || s == ".env" || s.starts_with(".env.") || s == "session.bin" {
                        return Err(format!("Access denied to sensitive path '{}'", s));
                    }
                }
            }
        }
        Ok(())
    }
}

fn now_secs() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0)
}

fn random_token(bytes: usize) -> String {
    let mut buf = vec![0u8; bytes];
    getrandom::getrandom(&mut buf).expect("OS CSPRNG unavailable");
    URL_SAFE_NO_PAD.encode(&buf)
}

fn constant_time_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    let mut diff = 0u8;
    for (&x, &y) in a.iter().zip(b.iter()) {
        diff |= x ^ y;
    }
    diff == 0
}

fn url_decode(input: &str) -> String {
    let mut out = Vec::with_capacity(input.len());
    let bytes = input.as_bytes();
    let mut i = 0;
    while i < bytes.len() {
        match bytes[i] {
            b'+' => {
                out.push(b' ');
                i += 1;
            }
            b'%' if i + 2 < bytes.len() => {
                if let Ok(hex) = u8::from_str_radix(&input[i + 1..i + 3], 16) {
                    out.push(hex);
                    i += 3;
                } else {
                    out.push(bytes[i]);
                    i += 1;
                }
            }
            b => {
                out.push(b);
                i += 1;
            }
        }
    }
    String::from_utf8_lossy(&out).to_string()
}

fn parse_form_urlencoded(s: &str) -> HashMap<String, String> {
    let mut map = HashMap::new();
    for pair in s.split('&') {
        if pair.is_empty() {
            continue;
        }
        if let Some((k, v)) = pair.split_once('=') {
            map.insert(url_decode(k), url_decode(v));
        }
    }
    map
}

fn url_encode_component(s: &str) -> String {
    let mut out = String::new();
    for b in s.bytes() {
        if b.is_ascii_alphanumeric() || matches!(b, b'-' | b'_' | b'.' | b'~') {
            out.push(b as char);
        } else {
            out.push_str(&format!("%{:02X}", b));
        }
    }
    out
}

fn is_allowed_redirect_uri(uri: &str) -> bool {
    uri.starts_with("https://")
        || uri.starts_with("http://localhost:")
        || uri.starts_with("http://127.0.0.1:")
}

fn tool_definitions(allow_write: bool) -> Value {
    let mut tools = vec![
        json!({
            "name": "list_dir",
            "description": "List files and subdirectories inside a relative path in the raven-x project.",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": { "type": "string", "description": "Relative directory path (default: '.')" }
                },
                "additionalProperties": false
            }
        }),
        json!({
            "name": "read_file",
            "description": "Read a text file inside the raven-x project (capped at 64 KB).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": { "type": "string", "description": "Relative file path" },
                    "start_line": { "type": "integer", "minimum": 1, "description": "1-based start line (optional)" },
                    "end_line": { "type": "integer", "minimum": 1, "description": "1-based inclusive end line (optional)" }
                },
                "required": ["path"],
                "additionalProperties": false
            }
        }),
        json!({
            "name": "search_text",
            "description": "Case-insensitive substring search across source files (skips build/ and third_party/).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "query": { "type": "string", "minLength": 1, "description": "Substring to search for" },
                    "path": { "type": "string", "description": "Optional relative subdirectory (default: '.')" }
                },
                "required": ["query"],
                "additionalProperties": false
            }
        }),
        json!({
            "name": "rebuild_raven_x",
            "description": "Touch src/*.c timestamps and run direct incremental CMake Release build for the raven_x target (no shell).",
            "inputSchema": {
                "type": "object",
                "properties": {},
                "additionalProperties": false
            }
        }),
    ];

    if allow_write {
        tools.push(json!({
            "name": "write_file",
            "description": "Write or overwrite a source file inside the allowlist (src/, ui/, config/, or CMakeLists.txt).",
            "inputSchema": {
                "type": "object",
                "properties": {
                    "path": { "type": "string", "description": "Relative file path" },
                    "content": { "type": "string", "description": "Full file contents to write" }
                },
                "required": ["path", "content"],
                "additionalProperties": false
            }
        }));
    }

    json!({ "tools": tools })
}

fn handle_tool_call(cfg: &ServerConfig, name: &str, args: &Value) -> Result<String, String> {
    match name {
        "list_dir" => {
            let rel = args.get("path").and_then(Value::as_str).unwrap_or(".");
            let dir = cfg.jail_existing(rel)?;
            if !dir.is_dir() {
                return Err(format!("'{}' is not a directory", rel));
            }
            let mut entries = Vec::new();
            for entry in fs::read_dir(&dir).map_err(|e| e.to_string())? {
                let entry = entry.map_err(|e| e.to_string())?;
                let file_name = entry.file_name().to_string_lossy().to_string();
                let kind = if entry.file_type().map(|t| t.is_dir()).unwrap_or(false) {
                    "dir"
                } else {
                    "file"
                };
                entries.push(format!("{kind}\t{file_name}"));
            }
            entries.sort();
            Ok(entries.join("\n"))
        }
        "read_file" => {
            let rel = args
                .get("path")
                .and_then(Value::as_str)
                .ok_or("Missing required string parameter 'path'")?;
            let path = cfg.jail_existing(rel)?;
            if !path.is_file() {
                return Err(format!("'{}' is not a regular file", rel));
            }
            let bytes = fs::read(&path).map_err(|e| e.to_string())?;
            let truncated = bytes.len() > MAX_READ_BYTES;
            let slice = if truncated { &bytes[..MAX_READ_BYTES] } else { &bytes[..] };
            let text = String::from_utf8_lossy(slice);

            let start_line = args.get("start_line").and_then(Value::as_u64).map(|v| v as usize);
            let end_line = args.get("end_line").and_then(Value::as_u64).map(|v| v as usize);

            let mut out = String::new();
            for (idx, line) in text.lines().enumerate() {
                let line_no = idx + 1;
                if let Some(s) = start_line {
                    if line_no < s {
                        continue;
                    }
                }
                if let Some(e) = end_line {
                    if line_no > e {
                        break;
                    }
                }
                out.push_str(&format!("{line_no}: {line}\n"));
            }
            if truncated {
                out.push_str("\n[truncated at 64 KB]\n");
            }
            Ok(out)
        }
        "search_text" => {
            let query = args
                .get("query")
                .and_then(Value::as_str)
                .filter(|s| !s.is_empty())
                .ok_or("Missing required non-empty string parameter 'query'")?;
            let rel = args.get("path").and_then(Value::as_str).unwrap_or(".");
            let start_dir = cfg.jail_existing(rel)?;
            let needle = query.to_ascii_lowercase();
            let mut results = Vec::new();
            search_recursive(&cfg.root, &start_dir, &needle, &mut results);
            if results.is_empty() {
                Ok("No matches found.".into())
            } else {
                Ok(results.join("\n"))
            }
        }
        "write_file" => {
            let rel = args
                .get("path")
                .and_then(Value::as_str)
                .ok_or("Missing required string parameter 'path'")?;
            let content = args
                .get("content")
                .and_then(Value::as_str)
                .ok_or("Missing required string parameter 'content'")?;
            let target = cfg.jail_writable(rel)?;
            fs::write(&target, content).map_err(|e| format!("Failed to write '{}': {e}", rel))?;
            Ok(format!("Wrote {} bytes to {}", content.len(), rel))
        }
        "rebuild_raven_x" => {
            // Touch src/*.c so incremental MSVC builds pick up patched files cleanly
            let src_dir = cfg.root.join("src");
            if let Ok(entries) = fs::read_dir(&src_dir) {
                let now_time = SystemTime::now();
                for entry in entries.flatten() {
                    let p = entry.path();
                    if p.extension().and_then(|e| e.to_str()).map(|e| e.eq_ignore_ascii_case("c")).unwrap_or(false) {
                        if let Ok(file) = OpenOptions::new().write(true).open(&p) {
                            let _ = file.set_modified(now_time);
                        }
                    }
                }
            }
            let output = Command::new("cmake")
                .args(["--build", "build", "--config", "Release", "--target", "raven_x"])
                .current_dir(&cfg.root)
                .output()
                .map_err(|e| format!("Failed to execute cmake: {e}"))?;
            let stdout = String::from_utf8_lossy(&output.stdout);
            let stderr = String::from_utf8_lossy(&output.stderr);
            Ok(format!(
                "exit_code: {}\n--- stdout ---\n{}\n--- stderr ---\n{}",
                output.status.code().unwrap_or(-1),
                stdout,
                stderr
            ))
        }
        other => Err(format!("Unknown tool: {other}")),
    }
}

fn search_recursive(root: &Path, dir: &Path, needle: &str, results: &mut Vec<String>) {
    if results.len() >= MAX_SEARCH_RESULTS {
        return;
    }
    let Ok(entries) = fs::read_dir(dir) else {
        return;
    };
    for entry in entries.flatten() {
        if results.len() >= MAX_SEARCH_RESULTS {
            break;
        }
        let path = entry.path();
        let name = entry.file_name().to_string_lossy().to_ascii_lowercase();
        if matches!(name.as_str(), "build" | "third_party" | ".git" | "target" | "mcp-server") {
            continue;
        }
        if path.is_dir() {
            search_recursive(root, &path, needle, results);
        } else if path.is_file() {
            let Ok(meta) = fs::metadata(&path) else {
                continue;
            };
            if meta.len() > 256 * 1024 {
                continue;
            }
            let Ok(text) = fs::read_to_string(&path) else {
                continue;
            };
            let display_rel = path
                .strip_prefix(root)
                .unwrap_or(&path)
                .to_string_lossy()
                .replace('\\', "/");
            for (idx, line) in text.lines().enumerate() {
                if line.to_ascii_lowercase().contains(needle) {
                    results.push(format!("{}:{}: {}", display_rel, idx + 1, line.trim()));
                    if results.len() >= MAX_SEARCH_RESULTS {
                        break;
                    }
                }
            }
        }
    }
}

fn json_response(status: u16, body: String) -> Response<std::io::Cursor<Vec<u8>>> {
    Response::from_string(body)
        .with_status_code(StatusCode(status))
        .with_header(Header::from_bytes("Content-Type", "application/json").unwrap())
        .with_header(Header::from_bytes("Cache-Control", "no-store").unwrap())
}

fn html_response(status: u16, body: String) -> Response<std::io::Cursor<Vec<u8>>> {
    Response::from_string(body)
        .with_status_code(StatusCode(status))
        .with_header(Header::from_bytes("Content-Type", "text/html; charset=utf-8").unwrap())
        .with_header(Header::from_bytes("Cache-Control", "no-store").unwrap())
}

fn dispatch_rpc(cfg: &ServerConfig, req: JsonRpcRequest) -> Option<JsonRpcResponse> {
    let id = req.id?;

    let resp = match req.method.as_str() {
        "initialize" => JsonRpcResponse {
            jsonrpc: "2.0",
            id,
            result: Some(json!({
                "protocolVersion": "2025-03-26",
                "capabilities": { "tools": {} },
                "serverInfo": {
                    "name": "raven-x-mcp",
                    "version": env!("CARGO_PKG_VERSION")
                }
            })),
            error: None,
        },
        "ping" => JsonRpcResponse {
            jsonrpc: "2.0",
            id,
            result: Some(json!({})),
            error: None,
        },
        "tools/list" => JsonRpcResponse {
            jsonrpc: "2.0",
            id,
            result: Some(tool_definitions(cfg.allow_write)),
            error: None,
        },
        "tools/call" => {
            let tool_name = req.params.get("name").and_then(Value::as_str).unwrap_or("");
            let tool_args = req.params.get("arguments").cloned().unwrap_or_else(|| json!({}));
            match handle_tool_call(cfg, tool_name, &tool_args) {
                Ok(text) => {
                    cfg.audit(tool_name, &tool_args, "ok");
                    JsonRpcResponse {
                        jsonrpc: "2.0",
                        id,
                        result: Some(json!({
                            "content": [{ "type": "text", "text": text }],
                            "isError": false
                        })),
                        error: None,
                    }
                }
                Err(err_msg) => {
                    cfg.audit(tool_name, &tool_args, "error");
                    JsonRpcResponse {
                        jsonrpc: "2.0",
                        id,
                        result: Some(json!({
                            "content": [{ "type": "text", "text": err_msg }],
                            "isError": true
                        })),
                        error: None,
                    }
                }
            }
        }
        other => JsonRpcResponse {
            jsonrpc: "2.0",
            id,
            result: None,
            error: Some(JsonRpcError {
                code: -32601,
                message: format!("Method not found: {other}"),
            }),
        },
    };
    Some(resp)
}

fn main() {
    let cfg = match ServerConfig::from_args() {
        Ok(c) => c,
        Err(e) => {
            eprintln!("raven-x-mcp startup error: {e}");
            std::process::exit(1);
        }
    };

    let server = match Server::http(&cfg.bind) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("Failed to bind HTTP server on {}: {e}", cfg.bind);
            std::process::exit(1);
        }
    };

    let mut oauth = OAuthState::new();

    eprintln!(
        "raven-x-mcp v{} listening on http://{}/mcp (public: {}, root: {}, write: {})",
        env!("CARGO_PKG_VERSION"),
        cfg.bind,
        cfg.public_url,
        cfg.root.display(),
        if cfg.allow_write { "enabled" } else { "disabled" }
    );

    for mut request in server.incoming_requests() {
        let full_url = request.url().to_string();
        let (url_path, query_str) = full_url.split_once('?').unwrap_or((full_url.as_str(), ""));
        let now = now_secs();
        oauth.prune_expired(now);

        match (request.method(), url_path) {
            (&Method::Get, "/health") => {
                let _ = request.respond(json_response(200, r#"{"status":"ok"}"#.into()));
            }
            (&Method::Get, "/.well-known/oauth-protected-resource")
            | (&Method::Get, "/.well-known/oauth-protected-resource/mcp") => {
                let body = json!({
                    "resource": format!("{}/mcp", cfg.public_url),
                    "authorization_servers": [cfg.public_url],
                    "bearer_methods_supported": ["header"]
                });
                let _ = request.respond(json_response(200, body.to_string()));
            }
            (&Method::Get, "/.well-known/oauth-authorization-server") => {
                let body = json!({
                    "issuer": cfg.public_url,
                    "authorization_endpoint": format!("{}/authorize", cfg.public_url),
                    "token_endpoint": format!("{}/token", cfg.public_url),
                    "registration_endpoint": format!("{}/register", cfg.public_url),
                    "response_types_supported": ["code"],
                    "grant_types_supported": ["authorization_code"],
                    "code_challenge_methods_supported": ["S256"],
                    "token_endpoint_auth_methods_supported": ["none", "client_secret_post"]
                });
                let _ = request.respond(json_response(200, body.to_string()));
            }
            (&Method::Post, "/register") => {
                let mut body = String::new();
                if request.as_reader().read_to_string(&mut body).is_err() {
                    let _ = request.respond(json_response(400, r#"{"error":"invalid_request"}"#.into()));
                    continue;
                }
                let val: Value = match serde_json::from_str(&body) {
                    Ok(v) => v,
                    Err(_) => {
                        let _ = request.respond(json_response(400, r#"{"error":"invalid_client_metadata"}"#.into()));
                        continue;
                    }
                };
                let redirect_uris: Vec<String> = val
                    .get("redirect_uris")
                    .and_then(Value::as_array)
                    .map(|arr| {
                        arr.iter()
                            .filter_map(Value::as_str)
                            .filter(|u| is_allowed_redirect_uri(u))
                            .map(String::from)
                            .collect()
                    })
                    .unwrap_or_default();
                if redirect_uris.is_empty() {
                    let _ = request.respond(json_response(400, r#"{"error":"invalid_redirect_uri"}"#.into()));
                    continue;
                }
                let client_id = format!("ravenx_{}", random_token(16));
                oauth.clients.insert(client_id.clone(), redirect_uris.clone());
                cfg.audit("oauth_register", &json!({"client_id": client_id}), "ok");
                let resp = json!({
                    "client_id": client_id,
                    "redirect_uris": redirect_uris,
                    "grant_types": ["authorization_code"],
                    "response_types": ["code"],
                    "token_endpoint_auth_method": "none"
                });
                let _ = request.respond(json_response(201, resp.to_string()));
            }
            (&Method::Get, "/authorize") => {
                let q = parse_form_urlencoded(query_str);
                let response_type = q.get("response_type").map(String::as_str).unwrap_or("");
                let client_id = q.get("client_id").cloned().unwrap_or_default();
                let redirect_uri = q.get("redirect_uri").cloned().unwrap_or_default();
                let code_challenge = q.get("code_challenge").cloned().unwrap_or_default();
                let code_challenge_method = q.get("code_challenge_method").map(String::as_str).unwrap_or("");
                let state = q.get("state").cloned();

                if response_type != "code"
                    || client_id.is_empty()
                    || !is_allowed_redirect_uri(&redirect_uri)
                    || code_challenge.is_empty()
                    || code_challenge_method != "S256"
                {
                    let _ = request.respond(html_response(
                        400,
                        "<h1>400 Bad Request</h1><p>OAuth 2.0 requires response_type=code, valid redirect_uri, and PKCE S256.</p>".into(),
                    ));
                    continue;
                }

                if let Some(allowed) = oauth.clients.get(&client_id) {
                    if !allowed.iter().any(|u| u == &redirect_uri) {
                        let _ = request.respond(html_response(400, "<h1>400 Bad Request</h1><p>Unregistered redirect_uri.</p>".into()));
                        continue;
                    }
                }

                let nonce = random_token(24);
                oauth.pending.insert(
                    nonce.clone(),
                    PendingAuth {
                        client_id: client_id.clone(),
                        redirect_uri,
                        code_challenge,
                        state,
                        expires_at: now + 300,
                    },
                );

                let html = format!(
                    r#"<!doctype html>
<html><head><meta charset="utf-8"><title>Authorize raven-x-mcp</title>
<style>body{{font-family:system-ui,sans-serif;max-width:420px;margin:60px auto;padding:20px;background:#111;color:#eee}}
input,button{{width:100%;padding:10px;margin-top:10px;box-sizing:border-box;font-size:15px}}
button{{background:#fff;color:#000;border:0;cursor:pointer;font-weight:600}}</style></head>
<body>
<h2>Authorize raven-x-mcp</h2>
<p>Client <code>{client_id}</code> is requesting access to your local <strong>raven-x</strong> MCP server.</p>
<form method="POST" action="/authorize">
<input type="hidden" name="nonce" value="{nonce}" />
<label>Passphrase</label>
<input type="password" name="passphrase" required autofocus />
<button type="submit">Approve Access</button>
</form></body></html>"#
                );
                let _ = request.respond(html_response(200, html));
            }
            (&Method::Post, "/authorize") => {
                let mut body = String::new();
                if request.as_reader().read_to_string(&mut body).is_err() {
                    let _ = request.respond(html_response(400, "Invalid form body".into()));
                    continue;
                }
                let form = parse_form_urlencoded(&body);
                let nonce = form.get("nonce").cloned().unwrap_or_default();
                let pass = form.get("passphrase").cloned().unwrap_or_default();

                let Some(pending) = oauth.pending.remove(&nonce) else {
                    let _ = request.respond(html_response(400, "Expired or invalid authorization session.".into()));
                    continue;
                };

                if !constant_time_eq(pass.as_bytes(), cfg.passphrase.as_bytes()) {
                    cfg.audit("oauth_authorize", &json!({"client_id": pending.client_id}), "denied");
                    let _ = request.respond(html_response(403, "<h1>403 Forbidden</h1><p>Invalid passphrase.</p>".into()));
                    continue;
                }

                let code = random_token(32);
                oauth.codes.insert(
                    code.clone(),
                    AuthCode {
                        client_id: pending.client_id.clone(),
                        redirect_uri: pending.redirect_uri.clone(),
                        code_challenge: pending.code_challenge,
                        expires_at: now + AUTH_CODE_TTL_SECS,
                    },
                );
                cfg.audit("oauth_authorize", &json!({"client_id": pending.client_id}), "approved");

                let sep = if pending.redirect_uri.contains('?') { '&' } else { '?' };
                let mut loc = format!("{}{}code={}", pending.redirect_uri, sep, url_encode_component(&code));
                if let Some(st) = pending.state {
                    loc.push_str(&format!("&state={}", url_encode_component(&st)));
                }
                let resp = Response::empty(StatusCode(302))
                    .with_header(Header::from_bytes("Location", loc).unwrap());
                let _ = request.respond(resp);
            }
            (&Method::Post, "/token") => {
                let mut body = String::new();
                if request.as_reader().read_to_string(&mut body).is_err() {
                    let _ = request.respond(json_response(400, r#"{"error":"invalid_request"}"#.into()));
                    continue;
                }
                let params = parse_form_urlencoded(&body);
                let grant_type = params.get("grant_type").map(String::as_str).unwrap_or("");
                let code = params.get("code").cloned().unwrap_or_default();
                let redirect_uri = params.get("redirect_uri").cloned().unwrap_or_default();
                let code_verifier = params.get("code_verifier").cloned().unwrap_or_default();
                let client_id = params.get("client_id").cloned().unwrap_or_default();

                if grant_type != "authorization_code" || code.is_empty() || code_verifier.is_empty() {
                    let _ = request.respond(json_response(400, r#"{"error":"invalid_request"}"#.into()));
                    continue;
                }

                let Some(saved) = oauth.codes.remove(&code) else {
                    let _ = request.respond(json_response(400, r#"{"error":"invalid_grant"}"#.into()));
                    continue;
                };

                if saved.expires_at <= now
                    || saved.redirect_uri != redirect_uri
                    || (!client_id.is_empty() && saved.client_id != client_id)
                {
                    let _ = request.respond(json_response(400, r#"{"error":"invalid_grant"}"#.into()));
                    continue;
                }

                let digest = Sha256::digest(code_verifier.as_bytes());
                let computed_challenge = URL_SAFE_NO_PAD.encode(digest);
                if !constant_time_eq(computed_challenge.as_bytes(), saved.code_challenge.as_bytes()) {
                    cfg.audit("oauth_token", &json!({"client_id": saved.client_id}), "pkce_failed");
                    let _ = request.respond(json_response(400, r#"{"error":"invalid_grant"}"#.into()));
                    continue;
                }

                let access_token = random_token(32);
                oauth.tokens.insert(access_token.clone(), now + ACCESS_TOKEN_TTL_SECS);
                cfg.audit("oauth_token", &json!({"client_id": saved.client_id}), "issued");

                let resp = json!({
                    "access_token": access_token,
                    "token_type": "Bearer",
                    "expires_in": ACCESS_TOKEN_TTL_SECS
                });
                let _ = request.respond(json_response(200, resp.to_string()));
            }
            (&Method::Options, "/mcp") => {
                let resp = Response::empty(StatusCode(204))
                    .with_header(Header::from_bytes("Access-Control-Allow-Origin", "*").unwrap())
                    .with_header(Header::from_bytes("Access-Control-Allow-Methods", "POST, DELETE, OPTIONS").unwrap())
                    .with_header(Header::from_bytes("Access-Control-Allow-Headers", "Content-Type, Authorization").unwrap());
                let _ = request.respond(resp);
            }
            (_, "/mcp") => {
                let auth_header = request
                    .headers()
                    .iter()
                    .find(|h| h.field.equiv("Authorization"))
                    .map(|h| h.value.as_str());

                if !cfg.check_auth(&mut oauth, auth_header) {
                    cfg.audit("auth", &json!({"url": url_path}), "unauthorized");
                    let www_auth = format!(
                        "Bearer resource_metadata=\"{}/.well-known/oauth-protected-resource\"",
                        cfg.public_url
                    );
                    let resp = json_response(401, r#"{"error":"unauthorized"}"#.into())
                        .with_header(Header::from_bytes("WWW-Authenticate", www_auth).unwrap());
                    let _ = request.respond(resp);
                    continue;
                }

                if request.method() == &Method::Delete {
                    let _ = request.respond(Response::empty(StatusCode(204)));
                    continue;
                }

                if request.method() != &Method::Post {
                    let _ = request.respond(json_response(405, r#"{"error":"method_not_allowed"}"#.into()));
                    continue;
                }

                let mut body = String::new();
                if let Some(len) = request.body_length() {
                    if len > MAX_BODY_BYTES {
                        let _ = request.respond(json_response(413, r#"{"error":"payload_too_large"}"#.into()));
                        continue;
                    }
                }
                if request.as_reader().read_to_string(&mut body).is_err() {
                    let _ = request.respond(json_response(400, r#"{"error":"invalid_utf8"}"#.into()));
                    continue;
                }

                let rpc_req: JsonRpcRequest = match serde_json::from_str(&body) {
                    Ok(r) => r,
                    Err(e) => {
                        let err_resp = JsonRpcResponse {
                            jsonrpc: "2.0",
                            id: Value::Null,
                            result: None,
                            error: Some(JsonRpcError {
                                code: -32700,
                                message: format!("Parse error: {e}"),
                            }),
                        };
                        let _ = request.respond(json_response(
                            400,
                            serde_json::to_string(&err_resp).unwrap_or_default(),
                        ));
                        continue;
                    }
                };

                match dispatch_rpc(&cfg, rpc_req) {
                    Some(resp) => {
                        let json_str = serde_json::to_string(&resp).unwrap_or_default();
                        let _ = request.respond(json_response(200, json_str));
                    }
                    None => {
                        let _ = request.respond(Response::empty(StatusCode(202)));
                    }
                }
            }
            _ => {
                let _ = request.respond(json_response(404, r#"{"error":"not_found"}"#.into()));
            }
        }
    }
}
