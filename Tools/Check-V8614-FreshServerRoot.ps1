#Requires -Version 5.1
<#
 Read-only preflight. Does not create, modify, rename or delete ANY files.
 Protects legacy V8.6.13/older ServerRoots from in-place metadata remapping.
#>
[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$ServerRoot)
$ErrorActionPreference='Stop'
if(Get-Process -Name FileServer -ErrorAction SilentlyContinue) {
 throw 'Stop all FileServer.exe instances before changing ServerRoot layout.'
}
$root=[IO.Path]::GetFullPath($ServerRoot).TrimEnd('\','/')
if(-not(Test-Path -LiteralPath $root -PathType Container)) {
 throw "ServerRoot must already exist as a directory: $root"
}
$rootEntry=Get-Item -LiteralPath $root -Force
if($rootEntry.Attributes -band [IO.FileAttributes]::ReparsePoint) {
 throw 'Reparse point/junction ServerRoot is not supported.'
}
$private=Join-Path $root '.fsync_state'
$marker=Join-Path $private 'layout_v8614\ACTIVE_V8614'
if(Test-Path -LiteralPath $marker -PathType Leaf) {
 $bytes=[IO.File]::ReadAllBytes($marker)
 $expect=[Text.Encoding]::ASCII.GetBytes("FSYN_LAYOUT_V2_ACTIVE`n")
 if(-not ($bytes.Length -eq $expect.Length -and
     [Text.Encoding]::ASCII.GetString($bytes) -ceq "FSYN_LAYOUT_V2_ACTIVE`n")) {
    throw 'Existing V8614 marker corrupted. No automatic repair.'
 }
 Write-Host 'PASS: Existing V8.6.14 active ServerRoot; proceed only after validating its Data/Metadata.'
 exit 0
}
$entries=@(Get-ChildItem -LiteralPath $root -Force)
if($entries.Count -gt 1 -or ($entries.Count -eq 1 -and $entries[0].Name -ne '.fsync_state')) {
 throw 'LEGACY_DATA/UNKNOWN_ROOT: NOT EMPTY. Use a NEW, EMPTY ServerRoot (do not change old metadata).'
}
if(Test-Path -LiteralPath $private) {
 $attrs=(Get-Item -LiteralPath $private -Force).Attributes
 if($attrs -band [IO.FileAttributes]::ReparsePoint) {throw 'Private metadata directory is a reparse point.'}
 if(@(Get-ChildItem -LiteralPath $private -Force).Count) {
    throw 'LEGACY_METADATA_LAYOUT: .fsync_state is not empty. Must not reuse this root.'
 }
}
Write-Host "PASS: Empty ServerRoot is eligible for new V8.6.14 layout: $root"
Write-Host 'No files were changed. New metadata will be created on first authenticated Client.'
