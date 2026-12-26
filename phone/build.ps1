# Builds the Android app (the console's touchscreen on a phone) into dist/PantallaTactil.apk, without
# Gradle: aapt2, javac, d8 and apksigner. Needs a JDK (17 or later) and the Android SDK's build-tools;
# android.jar is taken from the SDK or from build/p/android.
# The signing key is made the first time in build/phone/key.jks: an update must be signed with the same
# one, or the phone asks to uninstall the old app first.
param([switch]$Install)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$sdk = @($env:ANDROID_HOME, "$env:LOCALAPPDATA\Android\Sdk") | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if (-not $sdk) { throw 'The Android SDK was not found (ANDROID_HOME or %LOCALAPPDATA%\Android\Sdk).' }
$tools = Get-ChildItem "$sdk\build-tools" -Directory | Where-Object { $_.Name -match '^\d+(\.\d+)+$' } |
    Sort-Object { [version]$_.Name } | Select-Object -Last 1
$jar = @("$root\build\p\android\android.jar") + @(Get-ChildItem "$sdk\platforms" -Directory | ForEach-Object { "$($_.FullName)\android.jar" }) |
    Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $tools -or -not $jar) { throw 'build-tools or android.jar is missing.' }
function Run { & $args[0] $args[1..($args.Count - 1)]; if ($LASTEXITCODE) { throw "$($args[0]) failed" } }
$out = "$root\build\phone"
New-Item -ItemType Directory -Force $out, "$root\dist" | Out-Null
foreach ($d in 'classes', 'dex') { if (Test-Path "$out\$d") { Remove-Item -Recurse -Force "$out\$d" }; New-Item -ItemType Directory "$out\$d" | Out-Null }
Run "$($tools.FullName)\aapt2.exe" compile --dir "$PSScriptRoot\res" -o "$out\res.zip"
Run "$($tools.FullName)\aapt2.exe" link -o "$out\base.apk" -I $jar --manifest "$PSScriptRoot\AndroidManifest.xml" "$out\res.zip"
$sources = Get-ChildItem "$PSScriptRoot\src" -Recurse -Filter *.java | ForEach-Object { $_.FullName }
Run javac -nowarn -encoding UTF-8 --release 11 -classpath $jar -d "$out\classes" @sources
$classes = Get-ChildItem "$out\classes" -Recurse -Filter *.class | ForEach-Object { $_.FullName }
Run java -cp "$($tools.FullName)\lib\d8.jar" com.android.tools.r8.D8 --release --min-api 26 --lib $jar --output "$out\dex" @classes
Copy-Item "$out\base.apk" "$out\unaligned.apk" -Force
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$zip = [IO.Compression.ZipFile]::Open("$out\unaligned.apk", 'Update')
[void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, "$out\dex\classes.dex", 'classes.dex')
$zip.Dispose()
Run "$($tools.FullName)\zipalign.exe" -f 4 "$out\unaligned.apk" "$out\aligned.apk"
if (-not (Test-Path "$out\key.jks")) {
    Run keytool -genkeypair -keystore "$out\key.jks" -storepass android -keypass android -alias app -keyalg RSA -keysize 2048 -validity 10000 -dname 'CN=Pantalla tactil'
}
Run java -jar "$($tools.FullName)\lib\apksigner.jar" sign --ks "$out\key.jks" --ks-pass pass:android --out "$root\dist\PantallaTactil.apk" "$out\aligned.apk"
Write-Host "dist\PantallaTactil.apk ($((Get-Item "$root\dist\PantallaTactil.apk").Length) bytes)"
if ($Install) { Run "$sdk\platform-tools\adb.exe" install -r "$root\dist\PantallaTactil.apk" }
