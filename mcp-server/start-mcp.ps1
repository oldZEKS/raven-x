param(
    [switch]$AllowWrite
)

$ErrorActionPreference = "Stop"

$Root = "C:\Users\ZEKSTK\Downloads\Compressed\raven-x-v2\raven-x"
$Exe = Join-Path $Root "mcp-server\target\release\raven-x-mcp.exe"
$TokenFile = Join-Path $env:LOCALAPPDATA "RavenX\tunnel.token"

if (-not (Test-Path $TokenFile)) {
    Write-Error "Missing tunnel token at $TokenFile"
}
$TunnelToken = (Get-Content $TokenFile -Raw).Trim()

if (-not $env:RAVEN_MCP_PASSPHRASE) {
    $sec = Read-Host "Enter OAuth approval passphrase (min 8 chars)" -AsSecureString
    $bstr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($sec)
    try {
        $env:RAVEN_MCP_PASSPHRASE = [Runtime.InteropServices.Marshal]::PtrToStringAuto($bstr)
    } finally {
        [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($bstr)
    }
}

$env:RAVEN_MCP_PUBLIC_URL = "https://mcp.zeksnobeat.store"

$mcpArgs = @("--root", $Root)
if ($AllowWrite) {
    $mcpArgs += "--allow-write"
}

Write-Host "Starting raven-x-mcp on http://127.0.0.1:8787/mcp ..."
$mcpProc = Start-Process -FilePath $Exe -ArgumentList $mcpArgs -PassThru -NoNewWindow

try {
    Write-Host "Starting Cloudflare Tunnel for https://mcp.zeksnobeat.store/mcp (Ctrl+C to stop)..."
    & cloudflared tunnel run --token $TunnelToken
} finally {
    if ($mcpProc -and -not $mcpProc.HasExited) {
        Stop-Process -Id $mcpProc.Id -Force -ErrorAction SilentlyContinue
        Write-Host "Stopped raven-x-mcp."
    }
}
