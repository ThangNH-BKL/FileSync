#Requires -Version 5.1
# Strictly read-only inspection. No files deleted, moved, or created.
[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$ServerRoot)
$ErrorActionPreference='Stop'
$root=[IO.Path]::GetFullPath($ServerRoot).TrimEnd('\','/')
if([string]::IsNullOrWhiteSpace($root)){throw 'Invalid ServerRoot'}
if(-not(Test-Path -LiteralPath $root)) {
    $parent=Split-Path -Parent $root
    if(-not(Test-Path -LiteralPath $parent -PathType Container)) {
        throw "BLOCKED: ServerRoot parent is missing: $parent"
    }
    if((Get-Item -LiteralPath $parent -Force).Attributes -band [IO.FileAttributes]::ReparsePoint){
        throw 'BLOCKED: Parent path is a reparse point'
    }
    Write-Host "ELIGIBLE: Missing ServerRoot will be created by V8.6.15 on Start: $root"
    exit 0
}
$item=Get-Item -LiteralPath $root -Force
if(-not $item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    throw 'BLOCKED: ServerRoot is not a regular directory'
}
$private=Join-Path $root '.fsync_state'
if(Test-Path -LiteralPath (Join-Path $private 'layout_v8613')) {
    Write-Warning 'BLOCKED: V8.6.13 metadata detected. Do not delete or auto-migrate it.'
    exit 2
}
$marker=Join-Path $private 'layout_v8614\ACTIVE_V8614'
if(Test-Path -LiteralPath $marker -PathType Leaf) {
    $content=[IO.File]::ReadAllBytes($marker)
    $expected=[Text.Encoding]::ASCII.GetBytes("FSYN_LAYOUT_V2_ACTIVE`n")
    if($content.Length -ne $expected.Length -or
       [Text.Encoding]::ASCII.GetString($content) -cne "FSYN_LAYOUT_V2_ACTIVE`n") {
        Write-Warning 'BLOCKED: V8.6.14 marker corrupted; restore from backup, do not delete metadata.'
        exit 3
    }
    Write-Host "READY: V8.6.14/15 active layout: $root"
    exit 0
}
$entries=@(Get-ChildItem -LiteralPath $root -Force)
$unexpected=@($entries | Where-Object {$_.Name -ne '.fsync_state'})
if($unexpected.Count -gt 0) {
    Write-Warning "BLOCKED: data already exists ($($unexpected.Count) top-level entries). Use a NEW ServerRoot. Existing files are untouched."
    exit 2
}
if(Test-Path -LiteralPath $private) {
    $meta=Get-Item -LiteralPath $private -Force
    if(-not $meta.PSIsContainer -or ($meta.Attributes -band [IO.FileAttributes]::ReparsePoint)){
        Write-Warning 'BLOCKED: unsafe .fsync_state folder'
        exit 3
    }
    if(@(Get-ChildItem -LiteralPath $private -Force).Count -ne 0){
        Write-Warning 'BLOCKED: .fsync_state contains preexisting metadata without valid layout marker'
        exit 2
    }
}
Write-Host "ELIGIBLE: Empty ServerRoot: $root"
Write-Host 'No files were changed. The layout marker will be written at Server Start.'
