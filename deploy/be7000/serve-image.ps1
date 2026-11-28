# Временная передача одного образа по локальной сети, не для секретов и персональных данных.
# Автор: Мизикин Владислав. Дата: 28.11.2026.
[CmdletBinding()]
param(
    [Parameter(Mandatory=$true)][string]$File,
    [Parameter(Mandatory=$true)][string]$BindAddress,
    [string]$RouterAddress = '192.168.31.1',
    [ValidateRange(1024,65535)][int]$Port = 8088
)
$ErrorActionPreference = 'Stop'
$path = (Resolve-Path -LiteralPath $File).ProviderPath
if ([IO.Path]::GetExtension($path) -ne '.tar') { throw 'Допускается только несекретный образ Docker в формате .tar.' }
$localIp = [Net.IPAddress]::Parse($BindAddress)
$remoteIp = [Net.IPAddress]::Parse($RouterAddress)
if ($localIp.AddressFamily -ne [Net.Sockets.AddressFamily]::InterNetwork -or
    $remoteIp.AddressFamily -ne [Net.Sockets.AddressFamily]::InterNetwork -or
    $BindAddress -eq '0.0.0.0' -or $RouterAddress -eq '0.0.0.0') { throw 'Требуются явно указанные адреса IPv4.' }
$ruleName = 'JK-Image-Transfer-' + [Guid]::NewGuid().ToString('N')
$server = New-Object Net.HttpListener
$stream = $null
$ruleCreated = $false
try {
    # FileShare.Read исключает параллельную запись при расчёте хеша и передаче.
    $stream = [IO.File]::Open($path, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]::Read)
    $hash = (Get-FileHash -InputStream $stream -Algorithm SHA256).Hash
    $stream.Position = 0
    $server.Prefixes.Add("http://${BindAddress}:${Port}/")
    $server.Start()
    New-NetFirewallRule -Name $ruleName -DisplayName $ruleName -Direction Inbound -Action Allow `
        -Protocol TCP -LocalAddress $BindAddress -LocalPort $Port -RemoteAddress $RouterAddress -Profile Any | Out-Null
    $ruleCreated = $true
    Write-Host "SHA256: $hash"
    Write-Host "GET http://${BindAddress}:${Port}/image.tar (с $RouterAddress, 3 минуты для подключения)"
    Write-Host "Временное правило Windows Firewall: $ruleName"
    $pending = $server.GetContextAsync()
    if (-not $pending.Wait(180000)) { throw 'Истекло время ожидания запроса.' }
    $ctx = $pending.Result
    try {
        if (-not $ctx.Request.RemoteEndPoint.Address.Equals($remoteIp) -or
            $ctx.Request.HttpMethod -ne 'GET' -or $ctx.Request.RawUrl -ne '/image.tar') {
            $ctx.Response.StatusCode = 403
            throw 'Неожиданный запрос; файл не передан.'
        }
        $ctx.Response.ContentType = 'application/x-tar'
        $ctx.Response.ContentLength64 = $stream.Length
        $stream.CopyTo($ctx.Response.OutputStream)
        Write-Host 'Файл отправлен; проверьте SHA-256 у получателя.'
    } finally {
        $ctx.Response.Close()
    }
} finally {
    $server.Close()
    if ($stream) { $stream.Dispose() }
    if ($ruleCreated) { Remove-NetFirewallRule -Name $ruleName }
}
