# Установка мода в игру: Lua-часть + собранная MS2OnlineNative.dll (сборка: native\MS2OnlineNative\build.cmd).
# Строку "MS2Online : 1" в ue4ss\Mods\mods.txt добавляет один раз, если её нет.
$repo = Split-Path $PSScriptRoot -Parent
$mods = 'E:\Steam\steamapps\common\Sparta\MortalShell2\Binaries\Win64\ue4ss\Mods'
$dll = Join-Path $repo 'native\MS2OnlineNative\build\MS2OnlineNative.dll'

Copy-Item (Join-Path $repo 'mod\ue4ss\Mods\MS2Online') $mods -Recurse -Force
New-Item -ItemType Directory -Force "$mods\MS2Online\native" | Out-Null
if (Test-Path $dll) { Copy-Item $dll "$mods\MS2Online\native\" -Force } else { Write-Warning "нет $dll — собрать native\MS2OnlineNative\build.cmd" }

$list = Join-Path $mods 'mods.txt'
$text = [IO.File]::ReadAllText($list)
if ($text -notmatch 'MS2Online : 1') {
    $text = $text -replace 'Keybinds : 1', "MS2Online : 1`r`nKeybinds : 1"
    [IO.File]::WriteAllText($list, $text)
}
Get-ChildItem "$mods\MS2Online" -Recurse -File | ForEach-Object { $_.FullName.Substring($mods.Length + 1) }
