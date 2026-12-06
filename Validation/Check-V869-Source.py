from pathlib import Path
root=Path(__file__).resolve().parent.parent
server=(root/'Common/ClientSession.cpp').read_text(encoding='utf-8-sig')
client=(root/'Common/ClientEngine.cpp').read_text(encoding='utf-8-sig')
proto=(root/'Common/Protocol.h').read_text(encoding='utf-8-sig')
checks={
 'retention branch protocol v10 retains retry wire message': 'kVersion      = 13' in proto,
 'client/server retry handshake': all(x in client and x in server for x in ('FILE_RETRY_FULL',)),
 'server does not ACK failed SHA256': server.index('RetryBadReconstruction(done.relPath)') < server.index('const bool committed = v5_.destinationExistedAtStart'),
 'server uses per-file backoff': 'retryDelays_.Next(msg.relPath)' in server and 'retryDelays_.Next(path)' in server,
 'client defers locked snapshot file rather than abort': 'QueueSourceRetry(pending, "metadata locked during snapshot")' in client,
 'client eventually retries skipped file': 'ProcessSourceRetries(fc);' in client,
 'client checks stable age': 'IsSourceStable(mtime)' in client,
 'client transmits small file as literals': 'size <= safe_defer::kFullLiteralCutoff' in client,
 'client forces literal after failed server hash': 'fullLiteralPaths_.count(path)' in client,
 'Server still hashes staging before commit': 'ComputeFileSha256(staged,finalSha)' in server,
 'client only considers SHA-verified commit ACK success': 'case MsgType::FILE_COMMITTED:' in client,
 'no log rotation or publisher code': not any((root/'Tools').glob('*LiveLog*')) and not (root/'Common/ProducerLogRotation.h').exists(),
 'no old live source toggle': '.filesync_live_sources' not in client,
}
for title,success in checks.items():
    if not success: raise AssertionError(f'FAIL {title}')
    print('PASS',title)
