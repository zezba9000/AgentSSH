# Run after publish.bat. All network traffic stays on loopback.
param([switch]$Encrypt)

$ErrorActionPreference = 'Stop'
$mode = if ($Encrypt) { '--encrypt' } else { '' }
$otherMode = if ($Encrypt) { '' } else { '--encrypt' }
$algorithm = if ($Encrypt) { 'chacha20-hmac-sha256' } else { 'none' }
$dist = Join-Path (Split-Path $PSScriptRoot -Parent) 'dist'
$temp = Join-Path ([IO.Path]::GetTempPath()) ("assh-" + [guid]::NewGuid())

function Check($condition, $label) {
    if (!$condition) { throw "Failed: $label" }
}

function Free-Port {
    $listener = [Net.Sockets.TcpListener]::new([Net.IPAddress]::Loopback, 0)
    $listener.Start()
    try { $listener.LocalEndpoint.Port } finally { $listener.Stop() }
}

function Start-Child($name, $arguments, $directory = $PSScriptRoot) {
    $info = [Diagnostics.ProcessStartInfo]::new((Join-Path $dist $name), $arguments)
    $info.WorkingDirectory = $directory
    $info.UseShellExecute = $false
    $info.CreateNoWindow = $true
    $info.RedirectStandardInput = $true
    $info.RedirectStandardOutput = $true
    $info.RedirectStandardError = $true
    $info.StandardOutputEncoding = [Text.Encoding]::UTF8
    if ($null -eq $script:password) {
        $info.EnvironmentVariables.Remove('ASSH_PASSWORD')
    } else {
        $info.EnvironmentVariables['ASSH_PASSWORD'] = $script:password
    }
    [Diagnostics.Process]::Start($info)
}

function Stop-Child($child) {
    if ($child) {
        if (!$child.HasExited) { $child.Kill() }
        $child.WaitForExit()
        $child.Dispose()
    }
}

function Read-Log($child) {
    $line = $child.StandardOutput.ReadLineAsync()
    Check ($line.Wait(5000)) 'waiting for terminal output'
    if ($null -eq $line.Result) { throw $child.StandardError.ReadToEnd() }
    $line.Result
}

function Client($command, $code = 0, $lines = '', $clientMode = $mode) {
    $child = Start-Child 'assh.exe' "$clientMode -p $port 127.0.0.1 $command"
    try {
        $output = $child.StandardOutput.ReadToEndAsync()
        $bytes = [Text.Encoding]::UTF8.GetBytes($lines)
        if ($bytes.Length) { $child.StandardInput.BaseStream.Write($bytes, 0, $bytes.Length) }
        $child.StandardInput.Close()
        Check ($child.WaitForExit(5000)) "client timeout: $command"
        $reason = $child.StandardError.ReadToEnd()
        Check ($child.ExitCode -eq $code) "client $command returned $($child.ExitCode): $reason"
        if ($code -eq 0 -and $reason) { throw "Unexpected stderr for ${command}: $reason" }
        if ($code -eq 0) { $output.Result.TrimEnd() }
    } finally { Stop-Child $child }
}

function Post($body, $expected = 200) {
    try {
        $reply = Invoke-RestMethod "$url/command" -Method Post -ContentType 'application/json' `
            -Body ([Text.Encoding]::UTF8.GetBytes($body)) -TimeoutSec 5
        Check ($expected -eq 200 -and $reply.ok) "HTTP command: $body"
        $reply.output
    } catch {
        if ($expected -eq 200 -or [int]$_.Exception.Response.StatusCode -ne $expected) { throw }
    }
}

$server = $api = $null
try {
    $port = Free-Port
    $sub = [IO.Directory]::CreateDirectory((Join-Path $temp 'some files'))
    [IO.File]::WriteAllText((Join-Path $sub.FullName 'note.txt'), "one`r`ntwo")
    foreach ($script:password in @($null, '')) {
        $server = Start-Child 'asshd.exe' "$mode -p $port" $temp
        Check ($server.WaitForExit(5000)) 'server must not listen without a password'
        Check ($server.ExitCode -eq 2 -and $server.StandardError.ReadToEnd().Contains('ASSH_PASSWORD')) 'missing password error'
        Stop-Child $server
        $server = $null
    }
    $script:password = 'smoke-test'
    $server = Start-Child 'asshd.exe' "$mode -p $port" $temp
    Check ((Read-Log $server) -match 'password required') 'server defaults'
    $script:password = $null
    Client 'ls' 1
    $script:password = 'incorrect'
    Client 'ls' 1
    $script:password = 'smoke-test'
    Client 'status' 1 -clientMode $otherMode
    Check ((Client 'status') -match "encryption=$algorithm files=read-only") 'transport and default file access'
    Check ((Client 'ls') -eq 'some files/') 'ls uses the server working directory'
    $start = $temp.Replace('\', '/')
    $parent = $sub.Parent.Parent.FullName.Replace('\', '/')
    $drive = [IO.Path]::GetPathRoot($temp)
    $otherDrive = [IO.Path]::GetPathRoot($dist)
    Check ((Client 'pwd') -eq $start) 'pwd reports the real starting directory'
    Check ((Client 'cd some files') -eq "$start/some files") 'cd without --root'
    Check ((Client 'cd ../') -eq $parent) 'parent of the server launch directory'
    $shell = Client 'shell' 0 "cd ../`r`ncd $drive`r`npwd`r`ncd $($sub.FullName)`r`ncat .\note.txt`r`nexit`r`n"
    $drivePath = $drive.Replace('\', '/')
    Check ($shell.Contains("assh> $parent`r`nassh> $drivePath`r`nassh> $drivePath")) 'parent and Windows drive root'
    Check ($shell.Contains("assh> $start/some files`r`nassh> one`r`ntwo")) 'absolute path and backslash'
    Check ((Client "ls $($sub.FullName)") -eq 'note.txt') 'absolute Windows listing'
    Check ((Client 'cat some files/note.txt') -ceq "one`r`ntwo") 'cat without --root'
    Check ((Client 'exec echo Hello world') -ceq 'Hello world') 'portable exec'
    $long = 'a' * 4091
    Check ((Client "echo $long") -ceq $long) 'maximum command across record boundary'
    $httpPort = Free-Port
    $url = "http://127.0.0.1:$httpPort"
    $api = Start-Child 'assh.exe' "-p $port $mode --http $httpPort 127.0.0.1"
    Check ((Read-Log $api).Contains($url)) 'navigation HTTP startup'
    Check ((Post '{"command":"cd ../"}') -eq $parent) 'HTTP parent directory'
    Check ((Post (@{command="cd $otherDrive"} | ConvertTo-Json)) -eq $otherDrive.Replace('\', '/')) 'HTTP drive root'
    Check ((Post (@{command="cd $start"} | ConvertTo-Json)) -eq $start) 'HTTP return to starting drive'
    Check ((Post '{"command":"cat some files\\note.txt"}') -ceq "one`r`ntwo") 'HTTP relative path'
    Stop-Child $api
    $api = $null
    Stop-Child $server
    $server = $null

    [IO.File]::WriteAllText((Join-Path $temp 'limit.txt'), ('x' * 65536))
    [IO.File]::WriteAllText((Join-Path $temp 'large.txt'), ('x' * 65537))
    $script:password = 'smoke-test'
    $server = Start-Child 'asshd.exe' "$mode -p $port --root `"$temp`""
    Check ((Read-Log $server) -match 'password required') 'server password'
    $script:password = ''
    Client 'status' 1
    $script:password = 'smoke-test'
    Check ((Client 'ls') -match 'some files/') 'directory listing'
    Check ((Client 'cat limit.txt').Length -eq 65536) 'maximum reply'
    Client 'cat large.txt' 2
    Client 'cd ..' 2
    Client 'cd ..\' 2
    Client "cd $drive" 2
    Client "cat $($sub.FullName)\note.txt" 2
    $shell = Client 'shell' 0 "cd some files`r`npwd`r`ncat note.txt`r`nexit`r`n"
    Check ($shell.Contains("assh> /some files`r`nassh> /some files`r`nassh> one`r`ntwo")) "shell session: $shell"
    Check ((Client 'pwd') -eq '/') 'new session resets directory'

    $httpPort = Free-Port
    $url = "http://127.0.0.1:$httpPort"
    $api = Start-Child 'assh.exe' "-p $port $mode --http $httpPort 127.0.0.1"
    Check ((Read-Log $api).Contains($url)) 'HTTP startup'
    Check ((Invoke-RestMethod "$url/status" -TimeoutSec 5).output -match "encryption=$algorithm ") 'GET status'
    Check ((Read-Log $api) -ceq 'assh> status') 'HTTP command visible at prompt'
    Check ((Read-Log $api) -match 'files=read-only') 'HTTP output visible'
    Check ((Post '{"command":"cd some files"}') -eq '/some files') 'HTTP cd'
    Check ((Post '{"command":"cat note.txt"}') -ceq "one`r`ntwo") 'HTTP session and newlines'
    Check ((Post '{"command":"echo \"hi\" \\ \u00e9 \ud83d\ude00"}') -ceq
        ('"hi" \ ' + [char]233 + ' ' + [char]::ConvertFromUtf32(0x1f600))) 'JSON escapes'
    Post '{"command":"echo one\npwd"}' 400
    Post '{"command":"pwd","extra":true}' 400
    Post '{"command":"unknown"}' 422
    Check ((Post '{"command":"pwd"}') -eq '/some files') 'session after errors'
    "AgentSSH smoke tests passed (encryption=$algorithm)."
} finally {
    Stop-Child $api
    Stop-Child $server
    if ([IO.Directory]::Exists($temp)) { [IO.Directory]::Delete($temp, $true) }
}
