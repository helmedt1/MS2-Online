# Архив для другого игрока: UE4SS из установленной игры (только нужное, без читов и разведки) + мод + config.txt под Steam.
# Результат: dist\MS2Online-<дата>.zip (внутри — папка Win64 целиком, класть в ...\MortalShell2\Binaries\).
# Перед этим собрать DLL: native\MS2OnlineNative\build.cmd
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$win64 = 'E:\Steam\steamapps\common\Sparta\MortalShell2\Binaries\Win64'
$dll = Join-Path $repo 'native\MS2OnlineNative\build\MS2OnlineNative.dll'
$main = [IO.File]::ReadAllText((Join-Path $repo 'native\MS2OnlineNative\dllmain.cpp'))
if ($main -notmatch '#define MS2_VERSION "([^"]+)"') { throw 'нет MS2_VERSION в dllmain.cpp' }
$stage = Join-Path $repo "dist\MS2Online-$($Matches[1])"
if (Test-Path $stage) { Remove-Item -LiteralPath $stage -Recurse -Force -Confirm:$false }
$out = "$stage\Win64"
$utf8 = New-Object Text.UTF8Encoding($false)

if (-not (Test-Path $dll)) { throw "нет $dll — собрать native\MS2OnlineNative\build.cmd" }
New-Item -ItemType Directory -Force "$out\ue4ss\Mods" | Out-Null

# Загрузчик UE4SS и его файлы
Copy-Item "$win64\dwmapi.dll" $out
foreach ($f in 'UE4SS.dll', 'LICENSE') { Copy-Item "$win64\ue4ss\$f" "$out\ue4ss\" }
# Настройки: без окна консоли UE4SS и без горячей перезагрузки Lua (Ctrl+R роняет подключённого гостя)
$ini = [IO.File]::ReadAllText("$win64\ue4ss\UE4SS-settings.ini")
$ini = $ini -replace '(?m)^GuiConsoleEnabled\s*=.*$', 'GuiConsoleEnabled = 0' `
            -replace '(?m)^GuiConsoleVisible\s*=.*$', 'GuiConsoleVisible = 0' `
            -replace '(?m)^EnableHotReloadSystem\s*=.*$', 'EnableHotReloadSystem = 0'
[IO.File]::WriteAllText("$out\ue4ss\UE4SS-settings.ini", $ini, $utf8)

# Стандартные моды UE4SS, нужные для работы, и наш мод
foreach ($m in 'shared', 'BPModLoaderMod', 'BPML_GenericFunctions', 'Keybinds') {
    Copy-Item "$win64\ue4ss\Mods\$m" "$out\ue4ss\Mods\" -Recurse
}
Copy-Item (Join-Path $repo 'mod\ue4ss\Mods\MS2Online') "$out\ue4ss\Mods\" -Recurse
New-Item -ItemType Directory -Force "$out\ue4ss\Mods\MS2Online\native" | Out-Null
Copy-Item $dll "$out\ue4ss\Mods\MS2Online\native\"
Get-ChildItem "$out\ue4ss\Mods\MS2Online" -Recurse -Filter '*.log' | Remove-Item

# config.txt: Steam, адрес пустой — «Присоединиться» ищет хоста среди друзей
$cfgPath = "$out\ue4ss\Mods\MS2Online\config.txt"
$cfg = [IO.File]::ReadAllText($cfgPath, $utf8)
$cfg = $cfg -replace '(?m)^Transport=.*$', 'Transport=steam' -replace '(?m)^JoinAddress=.*$', 'JoinAddress='
[IO.File]::WriteAllText($cfgPath, $cfg, $utf8)

$list = @"
BPML_GenericFunctions : 1
BPModLoaderMod : 1
MS2Online : 1

; Built-in keybinds, do not move up!
Keybinds : 1
"@
[IO.File]::WriteAllText("$out\ue4ss\Mods\mods.txt", $list, $utf8)

Copy-Item (Join-Path $repo 'tools\package-readme.txt') "$stage\README.txt"
$zip = "$stage.zip"
Compress-Archive -Path "$stage\*" -DestinationPath $zip -Force
Get-Item $zip | Select-Object FullName, Length
