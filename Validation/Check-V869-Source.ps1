#Requires -Version 5.1
$ErrorActionPreference='Stop'
$root=Join-Path $PSScriptRoot '..'
$server=Get-Content -Raw -Encoding UTF8 (Join-Path $root 'Common\ClientSession.cpp')
$client=Get-Content -Raw -Encoding UTF8 (Join-Path $root 'Common\ClientEngine.cpp')
$proto=Get-Content -Raw -Encoding UTF8 (Join-Path $root 'Common\Protocol.h')
$checks=@(
 @{N='Protocol 9 with preserved retry frame';OK=($proto.Contains('kVersion      = 9') -and $proto.Contains('FILE_RETRY_FULL'))},
 @{N='Stable and retry state';OK=($client.Contains('ProcessSourceRetries(fc)') -and $client.Contains('IsSourceStable(mtime)'))},
 @{N='Snapshot locked-file recovery';OK=$client.Contains('QueueSourceRetry(pending, "metadata locked during snapshot")')},
 @{N='Server per-file deferred queue';OK=($server.Contains('retryDelays_.Next(msg.relPath)') -and $server.Contains('RetryBadReconstruction(done.relPath)'))},
 @{N='No ACK on mismatched file';OK=($server.IndexOf('RetryBadReconstruction(done.relPath)') -lt $server.IndexOf('const bool committed = v5_.destinationExistedAtStart'))},
 @{N='Client/Server ACK handshake';OK=($client.Contains('case MsgType::FILE_RETRY_FULL:') -and $server.Contains('MsgType::FILE_RETRY_FULL'))},
 @{N='Full literal after mismatch';OK=$client.Contains('fullLiteralPaths_.count(path)')},
 @{N='Client and Server labels';OK=((Get-Content -Raw (Join-Path $root 'FileClient\CFClientDlg.cpp')).Contains('FileClient V8.6.') -and (Get-Content -Raw (Join-Path $root 'FileServer\CFServerDlg.cpp')).Contains('FileServer V8.6.'))},
 @{N='No log publisher';OK=(!(Test-Path (Join-Path $root 'Tools\LiveLogPublisherWin.cpp')) -and !(Test-Path (Join-Path $root 'Common\ProducerLogRotation.h')))}
)
foreach($x in $checks){ if(-not $x.OK){throw ('FAIL '+$x.N)};Write-Host ('PASS '+$x.N)}
