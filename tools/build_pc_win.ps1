# build_pc_win.ps1 - compila el arnés PC (equivalente a Makefile.pc) con MinGW en Windows.
#   powershell -File tools/build_pc_win.ps1 [-Opt O2] [-Out build/pc/hmpc.exe] [-Dir build/pc]
param([string]$Opt = "O2", [string]$Dir = "build/pc", [string]$Extra = "")
$env:Path = "C:\msys64\mingw64\bin;" + $env:Path
New-Item -ItemType Directory -Force $Dir | Out-Null
$flags = @("-std=gnu11", "-$Opt", "-Iruntime", "-Igen", "-w", "-include", "tools/pc_win_compat.h")
if ($Extra) { $flags += $Extra.Split(" ") }
$hdrTime = (Get-ChildItem runtime\*.h, gen\*.h | Measure-Object LastWriteTime -Maximum).Maximum
$procs = @(); $objs = @()
foreach ($f in (@(Get-ChildItem runtime\*.c) + @(Get-ChildItem gen\*.c))) {
    $pre = if ($f.DirectoryName -like "*\gen") { "gen_" } else { "" }
    $o = "$Dir/$pre$($f.BaseName).o"
    $objs += $o
    if ((Test-Path $o) -and ((Get-Item $o).LastWriteTime -gt $f.LastWriteTime) -and ((Get-Item $o).LastWriteTime -gt $hdrTime)) { continue }
    while (@($procs | Where-Object { -not $_.HasExited }).Count -ge 8) { Start-Sleep -Milliseconds 200 }
    $a = $flags + @("-c", $f.FullName, "-o", $o)
    $procs += Start-Process -FilePath gcc -ArgumentList $a -NoNewWindow -PassThru
}
$procs | ForEach-Object { $_.WaitForExit() }
$bad = @($objs | Where-Object { -not (Test-Path $_) }).Count
if ($bad) { Write-Host "compile errors: $bad objects missing"; exit 1 }
$ld = @(); if ($Extra) { $ld += $Extra.Split(" ") }
& gcc @ld -o "$Dir/hmpc.exe" @objs -lm
