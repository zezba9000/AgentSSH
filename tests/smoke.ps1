# Run after publish_windows_x64.bat. All network traffic stays on loopback.
param([switch]$Encrypt)

$ErrorActionPreference = 'Stop'
$mode = if ($Encrypt) { '--encrypt' } else { '' }
$otherMode = if ($Encrypt) { '' } else { '--encrypt' }
$algorithm = if ($Encrypt) { 'chacha20-hmac-sha256' } else { 'none' }
$dist = if ($env:ASSH_TEST_DIST) { $env:ASSH_TEST_DIST } else { Join-Path (Split-Path $PSScriptRoot -Parent) 'dist' }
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
    $child = Start-Child 'assh.exe' "127.0.0.1 $clientMode -p $port $command" $localDir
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

function PostError($body, $expected) {
    try {
        [void](Invoke-RestMethod "$url/command" -Method Post -ContentType 'application/json' `
            -Body ([Text.Encoding]::UTF8.GetBytes($body)) -TimeoutSec 5)
    } catch {
        if ([int]$_.Exception.Response.StatusCode -eq $expected) {
            return ($_.ErrorDetails.Message | ConvertFrom-Json).output
        }
    }
    throw "Failed: HTTP $expected for $body"
}

function Wait-Until($condition, $label) {
    for ($i = 0; $i -lt 100; $i++) {
        if (& $condition) { return }
        Start-Sleep -Milliseconds 50
    }
    throw "Failed: $label"
}

# POST /stream answers with one JSON line per HTTP chunk while the command runs.
function Open-Stream($command) {
    $body = [Text.Encoding]::UTF8.GetBytes((@{command=$command} | ConvertTo-Json -Compress))
    $head = [Text.Encoding]::ASCII.GetBytes("POST /stream HTTP/1.1`r`nHost: 127.0.0.1:$httpPort`r`n" +
        "Content-Type: application/json`r`nContent-Length: $($body.Length)`r`n`r`n")
    $tcp = [Net.Sockets.TcpClient]::new('127.0.0.1', $httpPort)
    $stream = $tcp.GetStream()
    $stream.Write($head, 0, $head.Length)
    $stream.Write($body, 0, $body.Length)
    @{ tcp = $tcp; reader = [IO.StreamReader]::new($stream, [Text.Encoding]::UTF8) }
}

function Read-Event($events) {
    for (;;) {
        $line = $events.reader.ReadLineAsync()
        Check ($line.Wait(10000) -and $null -ne $line.Result) 'waiting for a stream event'
        if ($line.Result.StartsWith('{')) { return $line.Result | ConvertFrom-Json }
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
    Check ((Client 'pwd') -eq '\') 'server ready after interrupted upload'
    # The interrupted session is its own process and cleans up as it ends.
    Wait-Until { ![IO.Directory]::GetFiles($temp, '*.part').Length } 'no abandoned server staging files'
    Check (![IO.File]::Exists((Join-Path $temp 'interrupted.bin'))) 'no incomplete upload'
}

function Test-WriteDuringPull {
    # More than the sockets buffer, so the server stops part way with the file open.
    $path = Join-Path $temp 'growing.log'
    $file = [IO.File]::Create($path)
    $file.SetLength(64MB)
    $file.Dispose()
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
        $writer.WriteLine('pull growing.log')
        Check ($reader.ReadLine() -eq 'OK 5') 'test download accepted'
        # The pull must not stop a logger from appending or rotating the file.
        $log = [IO.FileStream]::new($path, 'Append', 'Write', 'ReadWrite')
        $log.WriteByte(10)
        $log.Dispose()
        [IO.File]::Move($path, (Join-Path $temp 'rotated.log'))
    } finally { $tcp.Dispose() }
    Check ((Client 'pwd') -eq '\') 'server ready after an abandoned download'
}

$server = $api = $slow = $events = $null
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
    Check ((Client 'status') -match "encryption=$algorithm files=read-write transfers=pull,push,replace,tree output=stream exec=on") 'transport and file access'
    $osInfo = Client 'os'
    Check ($osInfo -match 'os=windows' -and $osInfo -match 'name=Windows' -and
        $osInfo -match 'shell=cmd\.exe' -and $osInfo -match 'separator=\\') "os describes the server: $osInfo"
    # Anything that is not a portable command runs in cmd.exe on the server.
    Check ((Client 'echo %CD%') -eq $temp) 'host shell starts in the session directory'
    Check ((Client 'if defined ASSH_PASSWORD (echo leaked) else (echo clean)') -ceq 'clean') 'host shell has no password'
    Check ((Client 'echo abc| findstr b') -ceq 'abc') 'host shell pipe'
    Check ((Client 'exec echo one& echo two') -ceq "one`r`ntwo") 'host shell command sequence'
    $shell = Client 'shell' 0 "cd some files`r`necho %CD%`r`necho made> made.txt`r`ncat made.txt`r`nexit`r`n"
    Check ($shell.Contains("assh> $($sub.FullName)`r`nassh> `r`nassh> made")) "host shell session: $shell"
    Check ((Client 'ls') -eq 'some files/') 'ls uses the server working directory'
    # Paths are shown the way Windows writes them. Commands accept / as well.
    $start = $temp
    $parent = $sub.Parent.Parent.FullName
    $drive = [IO.Path]::GetPathRoot($temp)
    $otherDrive = [IO.Path]::GetPathRoot($dist)
    Check ((Client 'pwd') -eq $start) 'pwd reports the real starting directory'
    Check ((Client 'cd some files') -eq "$start\some files") 'cd without --root'
    Check ((Client "cd $($start.Replace('\', '/'))/some files") -eq "$start\some files") 'cd with forward slashes'
    Check ((Client 'cd ../') -eq $parent) 'parent of the server launch directory'
    $shell = Client 'shell' 0 "cd ../`r`ncd $drive`r`npwd`r`ncd $($sub.FullName)`r`ncat .\note.txt`r`nexit`r`n"
    $drivePath = $drive
    Check ($shell.Contains("assh> $parent`r`nassh> $drivePath`r`nassh> $drivePath")) 'parent and Windows drive root'
    Check ($shell.Contains("assh> $start\some files`r`nassh> one`r`ntwo")) 'absolute path and backslash'
    Check ((Client "ls $($sub.FullName)") -eq "made.txt`r`nnote.txt") 'absolute Windows listing'
    Check ((Client 'cat some files/note.txt') -ceq "one`r`ntwo") 'cat without --root'
    Check ((Client 'exec echo Hello world') -ceq 'Hello world') 'portable exec'
    $long = 'a' * 4091
    Check ((Client "echo $long") -ceq $long) 'maximum command across record boundary'
    # The CLI prints output as it arrives, so nothing is cut at 64 KiB.
    $all = Client 'for /L %i in (1,1,12000) do @echo %i'
    Check ($all.StartsWith("1`r`n2`r`n") -and $all.EndsWith("`r`n11999`r`n12000")) 'complete streamed output'
    # Each session has its own process: a second client works while the first waits.
    $slowCommand = 'echo first& ping -n 4 127.0.0.1 >nul& echo second'
    $slow = Start-Child 'assh.exe' "127.0.0.1 $mode -p $port `"$slowCommand`"" $localDir
    Check ((Read-Log $slow) -ceq 'first') 'output arrives while the command runs'
    Check ((Client 'echo fast') -ceq 'fast') 'second session during a running command'
    Check (!$slow.HasExited) 'first session still running'
    Check ((Read-Log $slow) -ceq 'second') 'rest of the streamed output'
    Check ($slow.WaitForExit(5000) -and $slow.ExitCode -eq 0) 'streamed command exit status'
    $httpPort = Free-Port
    $url = "http://127.0.0.1:$httpPort"
    $api = Start-Child 'assh.exe' "127.0.0.1 -p $port $mode --http $httpPort"
    Check ((Read-Log $api).Contains($url)) 'navigation HTTP startup'
    # The bridge prints every command and its output. Drain them so a long reply cannot fill the pipe.
    $apiLog = $api.StandardOutput.ReadToEndAsync()
    $apiErrors = $api.StandardError.ReadToEndAsync()
    Check ((Post '{"command":"cd ../"}') -eq $parent) 'HTTP parent directory'
    Check ((Post (@{command="cd $otherDrive"} | ConvertTo-Json)) -eq $otherDrive) 'HTTP drive root'
    Check ((Post (@{command="cd $start"} | ConvertTo-Json)) -eq $start) 'HTTP return to starting drive'
    Check ((Post '{"command":"cat some files\\note.txt"}') -ceq "one`r`ntwo") 'HTTP relative path'
    Check ((PostError '{"command":"echo partial& exit 3"}' 422) -ceq "partial`n[exit 3]") 'HTTP host command error'
    # \" inside a quoted argument is a quote for the program, so cmd.exe must
    # not run the | or & between two of them. A path that ends in \" still works.
    $inner = 'powershell -NoProfile -Command "Write-Output \"a|b & (c)\" | ForEach-Object { \"$_ > ^d\" }" | findstr d'
    Check ((Post (@{command=$inner} | ConvertTo-Json)) -ceq 'a|b & (c) > ^d') 'operators inside inner quotes'
    Check ((Post (@{command='echo "a\"b|c\"d"'} | ConvertTo-Json)) -ceq '"a\"b|c\"d"') 'inner quotes without a program'
    Check ((Post (@{command="dir /b `"$($sub.FullName)\`" & echo done"} | ConvertTo-Json)) -ceq
        "made.txt`r`nnote.txt`r`ndone") 'quoted path ending in a backslash'
    $big = Post '{"command":"for /L %i in (1,1,12000) do @echo %i"}'
    Check ($big.StartsWith("[earlier output truncated]`n") -and $big.EndsWith("`r`n12000") -and
        $big.Length -le 65536) 'HTTP reply keeps the newest 64 KiB'
    # A streamed request reports output before the command ends. Meanwhile
    # another request runs on its own session, in the shared directory.
    Check ((Post '{"command":"cd some files"}') -eq "$start\some files") 'HTTP shared directory'
    $events = Open-Stream $slowCommand
    $event = Read-Event $events
    Check ($event.output -ceq "first`r`n" -and $null -eq $event.ok) 'HTTP stream output while running'
    Check ((Post '{"command":"pwd"}') -eq "$start\some files") 'HTTP request during a running one'
    Check ((Post '{"command":"cd .."}') -eq $start) 'HTTP cd during a running request'
    Check ((Read-Event $events).output -ceq "second`r`n") 'HTTP stream continues'
    $event = Read-Event $events
    Check ($event.ok -eq $true -and $event.output -eq '') 'HTTP stream result'
    $events.tcp.Dispose()
    Check ((Post '{"command":"pwd"}') -eq $start) 'HTTP directory after a concurrent cd'
    # An HTTP client that leaves stops its command.
    $events = Open-Stream 'echo assh-cancel-test& ping -n 60 127.0.0.1 >nul'
    Check ((Read-Event $events).output -match 'assh-cancel-test') 'HTTP stream to cancel'
    $events.tcp.Dispose()
    $events = $null
    Wait-Until { !(Get-CimInstance Win32_Process -Filter "Name='cmd.exe'" |
        Where-Object CommandLine -like '*assh-cancel-test*') } 'leaving HTTP client stops its command'
    Check ((Post '{"command":"echo after cancel"}') -ceq 'after cancel') 'HTTP after a cancelled request'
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
    Check ((Client 'os') -match 'os=windows') 'os with --root'
    Client 'ver' 2
    Check ((Client 'echo %CD%') -ceq '%CD%') 'portable echo with --root'
    Check ((Client 'cat limit.txt').Length -eq 65536) 'maximum reply'
    Client 'cat large.txt' 2
    Client 'cd ..' 2
    Client 'cd ..\' 2
    Client "cd $drive" 2
    Client "cat $($sub.FullName)\note.txt" 2
    $shell = Client 'shell' 0 "cd some files`r`npwd`r`ncat note.txt`r`nexit`r`n"
    Check ($shell.Contains("assh> \some files`r`nassh> \some files`r`nassh> one`r`ntwo")) "shell session: $shell"
    Check ((Client 'pwd') -eq '\') 'new session resets directory'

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
    Check ($shell.Contains("Pushed 0 bytes.`r`nassh> Pulled 0 bytes.`r`nassh> \")) 'empty shell transfer'
    Check ((Get-Item -LiteralPath (Join-Path $localDir 'copy.bin')).Length -eq 0) 'empty file created'
    Client 'push empty.bin ../outside.bin' 2
    Client 'pull ../outside.bin copy2.bin' 2
    Client 'push missing.bin' 2
    Client 'pull "some files" folder.bin' 2
    Client 'push "input file.bin" empty.bin' 2
    Client 'pull empty.bin "input file.bin"' 2
    Check ((Get-FileHash -LiteralPath $source).Hash -eq $hash) 'refuse local overwrite'
    Check ((Get-Item -LiteralPath (Join-Path $temp 'empty.bin')).Length -eq 0) 'refuse remote overwrite'
    # A file that another program is writing, such as a log, can still be read.
    $log = [IO.FileStream]::new((Join-Path $temp 'live.log'), 'Create', 'Write', 'ReadWrite')
    try {
        $log.Write([Text.Encoding]::ASCII.GetBytes("first line`n"), 0, 11)
        $log.Flush()
        Check ((Client 'cat live.log') -ceq 'first line') 'cat a file open for writing'
        Check ((Client 'pull live.log') -eq 'Pulled 11 bytes.') 'pull a file open for writing'
    } finally { $log.Dispose() }
    # -f replaces an existing file on the receiving side, never a directory.
    Check ((Client 'push -f "input file.bin" empty.bin') -eq 'Pushed 196613 bytes.') 'push -f'
    Check ((Get-FileHash -LiteralPath (Join-Path $temp 'empty.bin')).Hash -eq $hash) 'replaced remote file'
    Check ((Client 'pull -f "some files/note.txt" copy.bin') -eq 'Pulled 8 bytes.') 'pull -f'
    Check ([IO.File]::ReadAllText((Join-Path $localDir 'copy.bin')) -ceq "one`r`ntwo") 'replaced local file'
    Client 'push -f "input file.bin" "some files"' 2
    Client 'push -x empty.bin other.bin' 2
    Check (![IO.File]::Exists((Join-Path $temp 'other.bin'))) 'unknown transfer option'
    # -r copies a directory with its subdirectories, including empty ones.
    $tree = [IO.Directory]::CreateDirectory((Join-Path $localDir 'tree'))
    [void]$tree.CreateSubdirectory('sub dir')
    [void]$tree.CreateSubdirectory('empty')
    [IO.File]::WriteAllText((Join-Path $tree.FullName 'a.txt'), 'alpha')
    [IO.File]::Copy($source, (Join-Path $tree.FullName 'sub dir\b.bin'))
    Check ((Client 'push -r tree "some files/tree copy"') -eq 'Pushed 2 files, 196618 bytes.') 'push -r'
    Check ((Get-FileHash -LiteralPath (Join-Path $sub.FullName 'tree copy\sub dir\b.bin')).Hash -eq $hash) 'remote tree file'
    Check ([IO.Directory]::Exists((Join-Path $sub.FullName 'tree copy\empty'))) 'remote empty directory'
    Client 'push -r tree "some files/tree copy"' 2
    Check ((Client 'push -rf tree "some files/tree copy"') -eq 'Pushed 2 files, 196618 bytes.') 'push -rf'
    Check ((Client 'pull -r "some files/tree copy" back') -eq 'Pulled 2 files, 196618 bytes.') 'pull -r'
    Check ((Get-FileHash -LiteralPath (Join-Path $localDir 'back\sub dir\b.bin')).Hash -eq $hash) 'local tree file'
    Check ([IO.File]::ReadAllText((Join-Path $localDir 'back\a.txt')) -ceq 'alpha' -and
        [IO.Directory]::Exists((Join-Path $localDir 'back\empty'))) 'local tree'
    Client 'pull -r "some files/note.txt" nothing' 2
    Check (![IO.Directory]::Exists((Join-Path $localDir 'nothing'))) 'pull -r needs a remote directory'
    Client 'push -r tree ../outside' 2
    if (!$Encrypt) {
        Test-InterruptedUpload
        Test-WriteDuringPull
    }

    $httpPort = Free-Port
    $url = "http://127.0.0.1:$httpPort"
    $api = Start-Child 'assh.exe' "127.0.0.1 -p $port $mode --http $httpPort" $localDir
    Check ((Read-Log $api).Contains($url)) 'HTTP startup'
    Check ((Invoke-RestMethod "$url/status" -TimeoutSec 5).output -match "encryption=$algorithm ") 'GET status'
    Check ((Read-Log $api) -ceq 'assh> status') 'HTTP command visible at prompt'
    Check ((Read-Log $api) -match 'transfers=pull,push') 'HTTP output visible'
    Check ((Post '{"command":"cd some files"}') -eq '\some files') 'HTTP cd'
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
    Check ((Post '{"command":"push -rf tree \"tree two\""}') -ceq 'Pushed 2 files, 196618 bytes.') 'HTTP directory upload'
    Check ((Get-FileHash -LiteralPath (Join-Path $sub.FullName 'tree two\sub dir\b.bin')).Hash -eq $hash) 'HTTP tree in remote cwd'
    Post '{"command":"pull missing.bin incomplete.bin"}' 422
    Post '{"command":"push empty.bin result.bin"}' 422
    Post '{"command":"push empty.bin extra invalid"}' 422
    Post '{"command":"pull \"unclosed"}' 422
    Check (![IO.File]::Exists((Join-Path $localDir 'incomplete.bin'))) 'no partial output'
    Check (![IO.Directory]::GetFiles($localDir, '*.part').Length) 'no abandoned client staging files'
    Check ((Post '{"command":"pwd"}') -eq '\some files') 'session after errors'
    "AgentSSH smoke tests passed (encryption=$algorithm)."
} finally {
    if ($events) { $events.tcp.Dispose() }
    Stop-Child $slow
    Stop-Child $api
    Stop-Child $server
    foreach ($directory in $localDir, $temp) {
        # A session process may still be ending in its working directory.
        for ($i = 0; [IO.Directory]::Exists($directory); $i++) {
            try { [IO.Directory]::Delete($directory, $true) } catch {
                if ($i -ge 50) { throw }
                Start-Sleep -Milliseconds 100
            }
        }
    }
}
