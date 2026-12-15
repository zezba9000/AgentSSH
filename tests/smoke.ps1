# Run after publish_windows_x64.bat. All network traffic stays on loopback.
param([switch]$Encrypt)

$ErrorActionPreference = 'Stop'
$mode = if ($Encrypt) { '--encrypt' } else { '' }
$otherMode = if ($Encrypt) { '' } else { '--encrypt' }
$algorithm = if ($Encrypt) { 'chacha20-hmac-sha256' } else { 'none' }
$dist = Join-Path (Split-Path $PSScriptRoot -Parent) 'dist'
$temp = Join-Path ([IO.Path]::GetTempPath()) ("assh-" + [guid]::NewGuid())
$localDir = "$temp-client"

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
    $child = Start-Child 'assh.exe' "$clientMode -p $port 127.0.0.1 $command" $localDir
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

function Test-InterruptedUpload {
    # Send one complete chunk and part of another, then close before EOF.
    $tcp = [Net.Sockets.TcpClient]::new('127.0.0.1', $port)
    try {
        $tcp.ReceiveTimeout = 5000
        $stream = $tcp.GetStream()
        $reader = [IO.StreamReader]::new($stream, [Text.Encoding]::ASCII)
        $writer = [IO.StreamWriter]::new($stream, [Text.Encoding]::ASCII)
        $writer.AutoFlush = $true
        Check ($reader.ReadLine() -eq 'ASSH/1 PASSWORD') 'test client greeting'
        $writer.WriteLine($script:password)
        Check ($reader.ReadLine() -eq 'ASSH/1 READY') 'test client login'
        $writer.WriteLine('push interrupted.bin')
        Check ($reader.ReadLine() -eq 'OK 5') 'test upload accepted'
        $ready = [char[]]::new(5)
        Check ($reader.ReadBlock($ready, 0, 5) -eq 5 -and ($ready -join '') -eq 'READY') 'upload preflight'
        $data = [byte[]](0, 3, 1, 0, 255, 0, 2, 42)
        $stream.Write($data, 0, $data.Length)
    } finally { $tcp.Dispose() }
    # A subsequent request only succeeds once the single-session server has cleaned up.
    Check ((Client 'pwd') -eq '/') 'server ready after interrupted upload'
    Check (![IO.File]::Exists((Join-Path $temp 'interrupted.bin'))) 'no incomplete upload'
    Check (![IO.Directory]::GetFiles($temp, '*.part').Length) 'no abandoned server staging files'
}

$server = $api = $null
try {
    $port = Free-Port
    $serverArgs = "$mode --bind 127.0.0.1 -p $port"
    [void][IO.Directory]::CreateDirectory($localDir)
    $sub = [IO.Directory]::CreateDirectory((Join-Path $temp 'some files'))
    [IO.File]::WriteAllText((Join-Path $sub.FullName 'note.txt'), "one`r`ntwo")
    foreach ($script:password in @($null, '')) {
        $server = Start-Child 'asshd.exe' $serverArgs $temp
        Check ($server.WaitForExit(5000)) 'server must not listen without a password'
        Check ($server.ExitCode -eq 2 -and $server.StandardError.ReadToEnd().Contains('ASSH_PASSWORD')) 'missing password error'
        Stop-Child $server
        $server = $null
    }
    $script:password = 'smoke-test'
    $server = Start-Child 'asshd.exe' $serverArgs $temp
    Check ((Read-Log $server).Contains("listening on 127.0.0.1:$port ")) 'loopback binding'
    Client 'echo partial& exit 3' 2
    Check ((Read-Log $server) -ceq 'asshd> echo partial& exit 3') 'server logs commands'
    $errorLine = $server.StandardError.ReadLineAsync()
    Check ($errorLine.Wait(5000) -and $errorLine.Result -eq 'asshd: [exit 3]') 'server logs only the exit status'
    # Drain redirected logs so a maximum-length command cannot fill the pipe.
    $serverLog = $server.StandardOutput.ReadToEndAsync()
    $serverErrors = $server.StandardError.ReadToEndAsync()
    $script:password = $null
    Client 'ls' 1
    $script:password = 'incorrect'
    Client 'ls' 1
    $script:password = 'smoke-test'
    Client 'status' 1 -clientMode $otherMode
    Check ((Client 'status') -match "encryption=$algorithm files=read-create transfers=pull,push exec=on") 'transport and file access'
    # Anything that is not a portable command runs in cmd.exe on the server.
    Check ((Client 'echo %CD%') -eq $temp) 'host shell starts in the session directory'
    Check ((Client 'if defined ASSH_PASSWORD (echo leaked) else (echo clean)') -ceq 'clean') 'host shell has no password'
    Check ((Client 'echo abc| findstr b') -ceq 'abc') 'host shell pipe'
    Check ((Client 'exec echo one& echo two') -ceq "one`r`ntwo") 'host shell command sequence'
    $shell = Client 'shell' 0 "cd some files`r`necho %CD%`r`necho made> made.txt`r`ncat made.txt`r`nexit`r`n"
    Check ($shell.Contains("assh> $($sub.FullName)`r`nassh> `r`nassh> made")) "host shell session: $shell"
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
    Check ((Client "ls $($sub.FullName)") -eq "made.txt`r`nnote.txt") 'absolute Windows listing'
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
    $server = Start-Child 'asshd.exe' "$serverArgs --root `"$temp`""
    Check ((Read-Log $server) -match 'password required') 'server password'
    $serverLog = $server.StandardOutput.ReadToEndAsync()
    $serverErrors = $server.StandardError.ReadToEndAsync()
    $script:password = ''
    Client 'status' 1
    $script:password = 'smoke-test'
    Check ((Client 'ls') -match 'some files/') 'directory listing'
    Check ((Client 'status') -match ' exec=off') 'no host shell with --root'
    Client 'ver' 2
    Check ((Client 'echo %CD%') -ceq '%CD%') 'portable echo with --root'
    Check ((Client 'cat limit.txt').Length -eq 65536) 'maximum reply'
    Client 'cat large.txt' 2
    Client 'cd ..' 2
    Client 'cd ..\' 2
    Client "cd $drive" 2
    Client "cat $($sub.FullName)\note.txt" 2
    $shell = Client 'shell' 0 "cd some files`r`npwd`r`ncat note.txt`r`nexit`r`n"
    Check ($shell.Contains("assh> /some files`r`nassh> /some files`r`nassh> one`r`ntwo")) "shell session: $shell"
    Check ((Client 'pwd') -eq '/') 'new session resets directory'

    # Client and server run in separate directories. Include arbitrary binary
    # bytes, multiple records and more than the 64 KiB text response limit.
    $binary = [byte[]]::new(196613)
    [Random]::new(1234).NextBytes($binary)
    $source = Join-Path $localDir 'input file.bin'
    [IO.File]::WriteAllBytes($source, $binary)
    $hash = (Get-FileHash -LiteralPath $source).Hash
    Check ((Client 'push "input file.bin" "some files/uploaded file.bin"') -eq 'Pushed 196613 bytes.') 'binary CLI push'
    Check ((Get-FileHash -LiteralPath (Join-Path $sub.FullName 'uploaded file.bin')).Hash -eq $hash) 'remote bytes'
    Check ((Client 'pull "some files/uploaded file.bin"') -eq 'Pulled 196613 bytes.') 'default pull basename'
    Check ((Get-FileHash -LiteralPath (Join-Path $localDir 'uploaded file.bin')).Hash -eq $hash) 'local bytes'
    [IO.File]::WriteAllBytes((Join-Path $localDir 'empty.bin'), [byte[]]::new(0))
    $shell = Client 'shell' 0 "push empty.bin`r`npull empty.bin copy.bin`r`npwd`r`nexit`r`n"
    Check ($shell.Contains("Pushed 0 bytes.`r`nassh> Pulled 0 bytes.`r`nassh> /")) 'empty shell transfer'
    Check ((Get-Item -LiteralPath (Join-Path $localDir 'copy.bin')).Length -eq 0) 'empty file created'
    Client 'push empty.bin ../outside.bin' 2
    Client 'pull ../outside.bin copy2.bin' 2
    Client 'push missing.bin' 2
    Client 'pull "some files" folder.bin' 2
    Client 'push "input file.bin" empty.bin' 2
    Client 'pull empty.bin "input file.bin"' 2
    Check ((Get-FileHash -LiteralPath $source).Hash -eq $hash) 'refuse local overwrite'
    Check ((Get-Item -LiteralPath (Join-Path $temp 'empty.bin')).Length -eq 0) 'refuse remote overwrite'
    if (!$Encrypt) { Test-InterruptedUpload }

    $httpPort = Free-Port
    $url = "http://127.0.0.1:$httpPort"
    $api = Start-Child 'assh.exe' "-p $port $mode --http $httpPort 127.0.0.1" $localDir
    Check ((Read-Log $api).Contains($url)) 'HTTP startup'
    Check ((Invoke-RestMethod "$url/status" -TimeoutSec 5).output -match "encryption=$algorithm ") 'GET status'
    Check ((Read-Log $api) -ceq 'assh> status') 'HTTP command visible at prompt'
    Check ((Read-Log $api) -match 'transfers=pull,push') 'HTTP output visible'
    Check ((Post '{"command":"cd some files"}') -eq '/some files') 'HTTP cd'
    Check ((Post '{"command":"cat note.txt"}') -ceq "one`r`ntwo") 'HTTP session and newlines'
    Check ((Post '{"command":"echo \"hi\" \\ \u00e9 \ud83d\ude00"}') -ceq
        ('"hi" \ ' + [char]233 + ' ' + [char]::ConvertFromUtf32(0x1f600))) 'JSON escapes'
    Post '{"command":"echo one\npwd"}' 400
    Post '{"command":"pwd","extra":true}' 400
    Post '{"command":"unknown"}' 422
    Check ((Post '{"command":"push \"input file.bin\" result.bin"}') -ceq 'Pushed 196613 bytes.') 'HTTP upload status only'
    Check ((Get-FileHash -LiteralPath (Join-Path $sub.FullName 'result.bin')).Hash -eq $hash) 'HTTP push in remote cwd'
    Check ((Post '{"command":"pull result.bin \"output file.bin\""}') -ceq 'Pulled 196613 bytes.') 'HTTP download status only'
    Check ((Get-FileHash -LiteralPath (Join-Path $localDir 'output file.bin')).Hash -eq $hash) 'HTTP pull in client cwd'
    Post '{"command":"pull missing.bin incomplete.bin"}' 422
    Post '{"command":"push empty.bin result.bin"}' 422
    Post '{"command":"push empty.bin extra invalid"}' 422
    Post '{"command":"pull \"unclosed"}' 422
    Check (![IO.File]::Exists((Join-Path $localDir 'incomplete.bin'))) 'no partial output'
    Check (![IO.Directory]::GetFiles($localDir, '*.part').Length) 'no abandoned client staging files'
    Check ((Post '{"command":"pwd"}') -eq '/some files') 'session after errors'
    "AgentSSH smoke tests passed (encryption=$algorithm)."
} finally {
    Stop-Child $api
    Stop-Child $server
    if ([IO.Directory]::Exists($localDir)) { [IO.Directory]::Delete($localDir, $true) }
    if ([IO.Directory]::Exists($temp)) { [IO.Directory]::Delete($temp, $true) }
}
