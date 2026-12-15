# Copyright(c) 2015-2026 Panos Karabelas
# Licensed under the Spartan Engine License. See license.md in the repository root.
# https://github.com/PanosK92/SpartanEngine/blob/master/license.md
# Commercial use requires written permission and negotiated payment terms.

param(
    [switch]$DownloadOnly,
    [switch]$BuildOnly,
    [switch]$IncludeDebug
)

$ErrorActionPreference = "Stop"

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$OutDir = Join-Path $Root "third_party\libraries\windows_arm64"
$WorkDir = Join-Path $Root "third_party\libraries\windows_arm64_build"
$AgilityDir = Join-Path $Root "third_party\d3d12_agility"

$SdlTag = "release-3.4.14"
$AssimpTag = "v6.0.5"
$FreeTypeTag = "VER-2-14-3"
$OpenXrTag = "release-1.1.62"
$PhysxCommit = "b97365c6ddb32fda8469bc788ec18024862b0368"
$LuaVersion = "5.4.8"
$DxcUrl = "https://github.com/microsoft/DirectXShaderCompiler/releases/download/v1.9.2607/dxc_2026_07_29.zip"
$AgilityVersion = "1.619.5"
$AgilityUrl = "https://www.nuget.org/api/v2/package/Microsoft.Direct3D.D3D12/$AgilityVersion"

New-Item -ItemType Directory -Force -Path $OutDir, $WorkDir | Out-Null

function Invoke-GitCloneTag {
    param([string]$Url, [string]$Tag, [string]$Dest)
    if (Test-Path $Dest) { return }
    Write-Host "== Cloning $Url ($Tag)"
    git clone --quiet --depth 1 --branch $Tag --recurse-submodules --shallow-submodules $Url $Dest
    if ($LASTEXITCODE -ne 0) { throw "git clone failed for $Url" }
}

function Invoke-GitCloneCommit {
    param([string]$Url, [string]$Commit, [string]$Dest, [string]$VerifySubpath = "")
    if ($VerifySubpath -and (Test-Path (Join-Path $Dest $VerifySubpath))) { return }
    if ((Test-Path $Dest) -and -not $VerifySubpath) { return }
    if (Test-Path $Dest) {
        Write-Host "== Cleaning incomplete checkout at $Dest"
        Remove-Item $Dest -Recurse -Force
    }
    Write-Host "== Fetching $Url ($Commit)"
    git init --quiet $Dest
    git -C $Dest fetch --quiet --depth 1 $Url $Commit
    if ($LASTEXITCODE -ne 0) { throw "git fetch failed for $Url" }
    git -C $Dest -c filter.lfs.smudge= -c filter.lfs.process= -c filter.lfs.required=false checkout --force --quiet FETCH_HEAD
    if ($LASTEXITCODE -ne 0) { throw "git checkout failed for $Url" }
}

function Invoke-FetchAll {
    Invoke-GitCloneTag "https://github.com/libsdl-org/SDL.git" $SdlTag (Join-Path $WorkDir "sdl")
    Invoke-GitCloneTag "https://github.com/assimp/assimp.git" $AssimpTag (Join-Path $WorkDir "assimp")
    Invoke-GitCloneTag "https://github.com/freetype/freetype.git" $FreeTypeTag (Join-Path $WorkDir "freetype")
    Invoke-GitCloneTag "https://github.com/KhronosGroup/OpenXR-SDK.git" $OpenXrTag (Join-Path $WorkDir "openxr")
    Invoke-GitCloneCommit "https://github.com/NVIDIA-Omniverse/PhysX.git" $PhysxCommit (Join-Path $WorkDir "physx") "physx\source"

    $LuaDir = Join-Path $WorkDir "lua-$LuaVersion"
    if (-not (Test-Path $LuaDir)) {
        $LuaTgz = Join-Path $WorkDir "lua-$LuaVersion.tar.gz"
        if (-not (Test-Path $LuaTgz)) {
            Write-Host "== Downloading Lua $LuaVersion"
            Invoke-WebRequest -Uri "https://www.lua.org/ftp/lua-$LuaVersion.tar.gz" -OutFile $LuaTgz
        }
        tar -xzf $LuaTgz -C $WorkDir
    }

    $DxcZip = Join-Path $WorkDir "dxc_arm64.zip"
    if (-not (Test-Path $DxcZip) -and -not (Test-Path (Join-Path $OutDir ".done_dxc_arm64"))) {
        try {
            Write-Host "== Downloading DXC v1.9.2607"
            Invoke-WebRequest -Uri $DxcUrl -OutFile $DxcZip
        }
        catch {
            Write-Warning "Failed to download DXC zip ($($_.Exception.Message)); will fall back to Windows SDK arm64 DXC if present."
        }
    }

    if (-not (Test-Path (Join-Path $AgilityDir "bin\arm64\D3D12Core.dll"))) {
        $Nupkg = Join-Path $WorkDir "d3d12_agility.nupkg"
        if (-not (Test-Path $Nupkg)) {
            Write-Host "== Downloading D3D12 Agility SDK $AgilityVersion"
            Invoke-WebRequest -Uri $AgilityUrl -OutFile $Nupkg
        }
    }

    $vcpkg = "C:\vcpkg\vcpkg.exe"
    if ((Test-Path $vcpkg) -and -not (Test-Path "C:\vcpkg\installed\arm64-windows-static\lib\FreeImage.lib") -and -not (Test-Path "C:\vcpkg\installed\arm64-windows-static\lib\FreeImaged.lib")) {
        Write-Host "== Installing freeimage:arm64-windows-static via vcpkg"
        & $vcpkg install freeimage:arm64-windows-static
        if ($LASTEXITCODE -ne 0) { throw "vcpkg install freeimage:arm64-windows-static failed" }
    }
}

function Initialize-Arm64MsvcEnv {
    if ($env:VSCMD_ARG_TGT_ARCH -eq "arm64" -and (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        return
    }
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    $vsPath = $null
    if (Test-Path $vswhere) {
        $vsPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.ARM64 -property installationPath | Select-Object -First 1
    }
    if (-not $vsPath) {
        $candidates = @(
            "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools",
            "C:\Program Files\Microsoft Visual Studio\2022\Community",
            "C:\Program Files\Microsoft Visual Studio\2022\Professional",
            "C:\Program Files\Microsoft Visual Studio\2022\Enterprise"
        )
        $vsPath = $candidates | Where-Object { Test-Path (Join-Path $_ "VC\Auxiliary\Build\vcvarsarm64.bat") } | Select-Object -First 1
    }
    if (-not $vsPath) { throw "MSVC ARM64 build tools (vcvarsarm64.bat) not found" }
    $vcvars = Join-Path $vsPath "VC\Auxiliary\Build\vcvarsarm64.bat"
    Write-Host "== Initializing MSVC ARM64 environment from $vcvars"
    $envDump = cmd /c "`"$vcvars`" >nul && set"
    foreach ($line in $envDump) {
        if ($line -match "^([^=]+)=(.*)$") {
            [System.Environment]::SetEnvironmentVariable($matches[1], $matches[2], "Process")
        }
    }
}

function Invoke-CMakeBuild {
    param(
        [string]$Src,
        [string]$Build,
        [string]$Config,
        [string[]]$ExtraArgs = @()
    )
    $crt = if ($Config -eq "Debug") { "MultiThreadedDebug" } else { "MultiThreaded" }
    $cmakeArgs = @(
        "-S", $Src,
        "-B", $Build,
        "-G", "Ninja",
        "-DCMAKE_SYSTEM_NAME=Windows",
        "-DCMAKE_SYSTEM_PROCESSOR=ARM64",
        "-DCMAKE_BUILD_TYPE=$Config",
        "-DCMAKE_POLICY_DEFAULT_CMP0091=NEW",
        "-DCMAKE_POLICY_DEFAULT_CMP0141=NEW",
        "-DCMAKE_MSVC_RUNTIME_LIBRARY=$crt",
        "-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded",
        "-Wno-dev"
    ) + $ExtraArgs
    if (Test-Path (Join-Path $Build "CMakeCache.txt")) {
        $cacheText = Get-Content (Join-Path $Build "CMakeCache.txt") -Raw
        if ($cacheText -match "/Zi") {
            Remove-Item $Build -Recurse -Force
        }
    }
    & cmake @cmakeArgs
    if ($LASTEXITCODE -ne 0) { throw "cmake configure failed for $Src ($Config)" }
    & cmake --build $Build --parallel
    if ($LASTEXITCODE -ne 0) { throw "cmake build failed for $Src ($Config)" }
}

function Assert-StaticMtLib {
    param([string]$LibPath)
    if (-not (Test-Path $LibPath)) { throw "Missing expected static library: $LibPath" }
    $directives = & dumpbin /directives $LibPath 2>$null | Out-String
    if ($directives -match "MSVCRT\.lib|MSVCRTD\.lib|MSVCPRT\.lib|MSVCPRTD\.lib|RuntimeLibrary=MD_DynamicRelease|RuntimeLibrary=MDd_DynamicDebug") {
        throw "Dynamic CRT directive detected in $LibPath!"
    }
}

function Invoke-Step {
    param([string]$Name, [scriptblock]$Action)
    $stamp = Join-Path $OutDir ".done_$Name"
    if (Test-Path $stamp) {
        Write-Host "== ${Name}: present, skipping"
        return
    }
    Write-Host "== ${Name}: building"
    & $Action
    New-Item -ItemType File -Force -Path $stamp | Out-Null
}

function Build-Sdl {
    param([string]$Config, [string]$Suffix)
    $src = Join-Path $WorkDir "sdl"
    $bld = Join-Path $WorkDir "sdl\build_arm64_$Config"
    Invoke-CMakeBuild $src $bld $Config @(
        "-DSDL_SHARED=OFF", "-DSDL_STATIC=ON", "-DSDL_TEST_LIBRARY=OFF", "-DSDL_TESTS=OFF", "-DSDL_EXAMPLES=OFF"
    )
    $lib = Get-ChildItem $bld -Filter "SDL3*.lib" -Recurse | Select-Object -First 1
    $dest = Join-Path $OutDir "SDL3$Suffix.lib"
    Copy-Item $lib.FullName $dest -Force
    Assert-StaticMtLib $dest
}

function Build-Assimp {
    param([string]$Config, [string]$Suffix)
    $src = Join-Path $WorkDir "assimp"
    $bld = Join-Path $WorkDir "assimp\build_arm64_$Config"
    Invoke-CMakeBuild $src $bld $Config @(
        "-DASSIMP_NO_EXPORT=ON",
        "-DBUILD_SHARED_LIBS=OFF",
        "-DASSIMP_BUILD_TESTS=OFF",
        "-DASSIMP_BUILD_ASSIMP_TOOLS=OFF",
        "-DASSIMP_BUILD_SAMPLES=OFF",
        "-DASSIMP_WARNINGS_AS_ERRORS=OFF",
        "-DASSIMP_BUILD_ZLIB=ON",
        "-DASSIMP_INSTALL=OFF",
        "-DASSIMP_INJECT_DEBUG_POSTFIX=OFF",
        "-DCMAKE_CXX_FLAGS=/EHsc /Z7 /D_CRT_SECURE_NO_WARNINGS",
        "-DCMAKE_C_FLAGS=/Z7 /D_CRT_SECURE_NO_WARNINGS"
    )
    $assimpLib = Get-ChildItem $bld -Filter "assimp*.lib" -Recurse | Select-Object -First 1
    $zlibLib = Get-ChildItem $bld -Filter "zlibstatic*.lib" -Recurse | Select-Object -First 1
    $destAssimp = Join-Path $OutDir "assimp$Suffix.lib"
    $destZlib = Join-Path $OutDir "zlibstatic$Suffix.lib"
    Copy-Item $assimpLib.FullName $destAssimp -Force
    Copy-Item $zlibLib.FullName $destZlib -Force
    Assert-StaticMtLib $destAssimp
    Assert-StaticMtLib $destZlib
}

function Build-FreeType {
    param([string]$Config, [string]$Suffix)
    $src = Join-Path $WorkDir "freetype"
    $bld = Join-Path $WorkDir "freetype\build_arm64_$Config"
    Invoke-CMakeBuild $src $bld $Config @(
        "-DBUILD_SHARED_LIBS=OFF", "-DFT_DISABLE_ZLIB=ON", "-DFT_DISABLE_BZIP2=ON",
        "-DFT_DISABLE_PNG=ON", "-DFT_DISABLE_HARFBUZZ=ON", "-DFT_DISABLE_BROTLI=ON"
    )
    $lib = Get-ChildItem $bld -Filter "freetype*.lib" -Recurse | Select-Object -First 1
    $dest = Join-Path $OutDir "freetype$Suffix.lib"
    Copy-Item $lib.FullName $dest -Force
    Assert-StaticMtLib $dest
}

function Build-OpenXr {
    param([string]$Config, [string]$Suffix)
    $src = Join-Path $WorkDir "openxr"
    $bld = Join-Path $WorkDir "openxr\build_arm64_$Config"
    $loaderCmake = Join-Path $src "src\loader\CMakeLists.txt"
    if (Test-Path $loaderCmake) {
        $cmText = Get-Content $loaderCmake -Raw
        if ($cmText -match 'MultiThreaded\$<\$<CONFIG:Debug>:Debug>DLL') {
            $cmText = $cmText.Replace('"MultiThreaded$<$<CONFIG:Debug>:Debug>DLL"', '"MultiThreaded$<$<CONFIG:Debug>:Debug>"')
            Set-Content $loaderCmake $cmText -NoNewline
        }
    }
    Invoke-CMakeBuild $src $bld $Config @(
        "-DDYNAMIC_LOADER=OFF", "-DBUILD_TESTS=OFF", "-DBUILD_API_LAYERS=OFF", "-DBUILD_WITH_SYSTEM_JSONCPP=OFF"
    )
    $lib = Get-ChildItem (Join-Path $bld "src\loader") -Filter "openxr_loader*.lib" -Recurse | Select-Object -First 1
    $dest = Join-Path $OutDir "openxr_loader$Suffix.lib"
    Copy-Item $lib.FullName $dest -Force
    Assert-StaticMtLib $dest
}

function Build-Lua {
    param([string]$Config, [string]$Suffix)
    $src = Join-Path $WorkDir "lua-$LuaVersion\src"
    $objDir = Join-Path $WorkDir "lua-$LuaVersion\obj_arm64_$Config"
    New-Item -ItemType Directory -Force -Path $objDir | Out-Null
    $excluded = @("lua.c", "luac.c", "onelua.c", "ltests.c")
    $cFiles = Get-ChildItem $src -Filter "*.c" | Where-Object { $excluded -notcontains $_.Name }
    $optFlags = if ($Config -eq "Debug") { @("/MTd", "/Od", "/Z7") } else { @("/MT", "/O2", "/DNDEBUG") }
    $objs = @()
    foreach ($f in $cFiles) {
        $obj = Join-Path $objDir ($f.BaseName + ".obj")
        $objs += $obj
        & cl.exe /nologo /c /W0 @optFlags "/Fo$obj" $f.FullName
        if ($LASTEXITCODE -ne 0) { throw "cl.exe failed on $($f.Name)" }
    }
    $dest = Join-Path $OutDir "lua$Suffix.lib"
    & lib.exe /nologo "/OUT:$dest" @objs
    if ($LASTEXITCODE -ne 0) { throw "lib.exe failed for lua" }
    Assert-StaticMtLib $dest
}

function Build-PhysX {
    param([string]$Config, [string]$Suffix)
    $physx = Join-Path $WorkDir "physx\physx"
    $srcRoot = Join-Path $physx "source"
    $objRoot = Join-Path $physx "build_arm64_$Config\obj"
    New-Item -ItemType Directory -Force -Path $objRoot | Out-Null

    # Patch FdTempAllocator.cpp if needed (matches macos/web build)
    $tempAlloc = Join-Path $srcRoot "foundation\FdTempAllocator.cpp"
    if (Test-Path $tempAlloc) {
        $content = Get-Content $tempAlloc -Raw
        if ($content -match "PxHighestSetBit\(PxU32\(size\) \+ sizeof\(Chunk\) - 1\)") {
            $content = $content.Replace("PxHighestSetBit(PxU32(size) + sizeof(Chunk) - 1)", "PxHighestSetBit(PxU32(size + sizeof(Chunk) - 1))")
            Set-Content $tempAlloc $content -NoNewline
        }
    }

    # Patch SnSerialUtils.cpp for Windows ARM64 binary platform tag (PX_WINDOWS_FAMILY && PX_A64)
    $serialUtils = Join-Path $srcRoot "physxextensions\src\serialization\SnSerialUtils.cpp"
    if (Test-Path $serialUtils) {
        $content = Get-Content $serialUtils -Raw
        if ($content -match "PX_WINDOWS && PX_A64") {
            $content = $content.Replace("PX_WINDOWS && PX_A64", "PX_WINDOWS_FAMILY && PX_A64")
            Set-Content $serialUtils $content -NoNewline
        }
        elseif ($content -notmatch "PX_WINDOWS_FAMILY && PX_A64") {
            $content = $content.Replace("#define SN_NUM_BINARY_PLATFORMS 9", "#define SN_NUM_BINARY_PLATFORMS 10")
            $content = $content.Replace("PX_MAKE_FOURCC('L','A','6','4')", "PX_MAKE_FOURCC('L','A','6','4'),`n`tPX_MAKE_FOURCC('W','A','6','4')")
            $content = $content.Replace("`"linuxaarch64`"", "`"linuxaarch64`",`n`t`"winarm64`"")
            $content = $content.Replace("#elif PX_LINUX && PX_A64`r`n`treturn sBinaryPlatformTags[8];", "#elif PX_LINUX && PX_A64`r`n`treturn sBinaryPlatformTags[8];`r`n#elif PX_WINDOWS_FAMILY && PX_A64`r`n`treturn sBinaryPlatformTags[9];")
            $content = $content.Replace("#elif PX_LINUX && PX_A64`n`treturn sBinaryPlatformTags[8];", "#elif PX_LINUX && PX_A64`n`treturn sBinaryPlatformTags[8];`n#elif PX_WINDOWS_FAMILY && PX_A64`n`treturn sBinaryPlatformTags[9];")
            Set-Content $serialUtils $content -NoNewline
        }
    }

    # Build the exact CPU PhysX modules Spartan links, using Ninja + MSVC ARM64 /MT (or /MTd)
    $modules = @(
        @{ Lib = "PhysXFoundation_static_64"; Dirs = @("foundation") },
        @{ Lib = "PhysXCommon_static_64"; Dirs = @("common", "geomutils") },
        @{ Lib = "PhysX_static_64"; Dirs = @("physx", "lowlevel", "lowlevelaabb", "lowleveldynamics", "simulationcontroller", "scenequery", "task", "immediatemode", "physxmetadata") },
        @{ Lib = "PhysXExtensions_static_64"; Dirs = @("physxextensions") },
        @{ Lib = "PhysXPvdSDK_static_64"; Dirs = @("pvd", "filebuf") },
        @{ Lib = "PhysXVehicle_static_64"; Dirs = @("physxvehicle") },
        @{ Lib = "PhysXCharacterKinematic_static_64"; Dirs = @("physxcharacterkinematic") }
    )

    $incDirs = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::OrdinalIgnoreCase)
    $null = $incDirs.Add((Join-Path $physx "include"))
    $allSubdirs = Get-ChildItem $srcRoot -Directory -Recurse
    foreach ($d in $allSubdirs) {
        $parts = $d.FullName.Substring($srcRoot.Length).TrimStart('\').Split('\') | ForEach-Object { $_.ToLowerInvariant() }
        if ($parts -contains "unix" -or $parts -contains "linux" -or $parts -contains "osx" -or $parts -contains "android" -or $parts -contains "gpu") { continue }
        $null = $incDirs.Add($d.FullName)
    }
    foreach ($m in @("foundation", "common", "geomutils", "physx", "lowlevel", "lowlevelaabb", "lowleveldynamics", "simulationcontroller", "scenequery", "task", "immediatemode", "physxextensions", "physxvehicle", "physxcharacterkinematic", "physxmetadata", "pvd", "filebuf", "fastxml")) {
        $null = $incDirs.Add((Join-Path $srcRoot $m))
        $null = $incDirs.Add((Join-Path $srcRoot "$m\include"))
        $null = $incDirs.Add((Join-Path $srcRoot "$m\src"))
    }

    $incArgs = ($incDirs | ForEach-Object { "-I$($_.Replace('\', '/'))" })
    $crtFlag = if ($Config -eq "Debug") { "/MTd /Od /Z7 /D_DEBUG /DPX_DEBUG=1 /DPX_CHECKED=1" } else { "/MT /O2 /DNDEBUG" }
    $defs = "/DPX_PHYSX_STATIC_LIB /DPX_SUPPORT_PVD=1 /DPX_SUPPORT_OMNI_PVD=0 /DPX_SUPPORT_GPU_PHYSX=0 /D_CRT_SECURE_NO_WARNINGS /DWIN32 /D_WIN64"

    $ninjaPath = Join-Path $physx "build_arm64_$Config\build.ninja"
    $sb = [System.Text.StringBuilder]::new()
    $null = $sb.AppendLine("cxx = cl.exe")
    $null = $sb.AppendLine("ar = lib.exe")
    $null = $sb.AppendLine("cflags = /nologo /std:c++17 /EHsc /W0 /Zc:preprocessor $crtFlag $defs $($incArgs -join ' ')")
    $null = $sb.AppendLine("rule cc")
    $null = $sb.AppendLine("  command = `$cxx `$cflags /c `$in /Fo`$out")
    $null = $sb.AppendLine("  description = CC `$in")
    $null = $sb.AppendLine("rule ar")
    $null = $sb.AppendLine("  command = `$ar /nologo /OUT:`$out @`$out.rsp")
    $null = $sb.AppendLine("  rspfile = `$out.rsp")
    $null = $sb.AppendLine("  rspfile_content = `$in")
    $null = $sb.AppendLine("  description = AR `$out")

    $targets = @()
    foreach ($mod in $modules) {
        $libObjs = @()
        foreach ($dir in $mod.Dirs) {
            $dirPath = Join-Path $srcRoot $dir
            if (-not (Test-Path $dirPath)) { continue }
            $cpps = Get-ChildItem $dirPath -Filter "*.cpp" -Recurse | Where-Object {
                $rel = $_.FullName.Substring($srcRoot.Length).TrimStart('\')
                $parts = $rel.Split('\') | ForEach-Object { $_.ToLowerInvariant() }
                -not ($parts -contains "unix" -or $parts -contains "linux" -or $parts -contains "osx" -or $parts -contains "android" -or $parts -contains "gpu" -or $parts -contains "device")
            }
            foreach ($cpp in $cpps) {
                $relSafe = $cpp.FullName.Substring($srcRoot.Length).TrimStart('\').Replace('\', '_').Replace(':', '_')
                $obj = (Join-Path $objRoot "$relSafe.obj").Replace('\', '/').Replace(':', '$:')
                $srcEsc = $cpp.FullName.Replace('\', '/').Replace(':', '$:')
                $null = $sb.AppendLine("build ${obj}: cc ${srcEsc}")
                $libObjs += $obj
            }
        }
        $outLib = (Join-Path $OutDir "$($mod.Lib)$Suffix.lib")
        $outLibEsc = $outLib.Replace('\', '/').Replace(':', '$:')
        $null = $sb.AppendLine("build ${outLibEsc}: ar $($libObjs -join ' ')")
        $targets += $outLib
    }
    Set-Content -Path $ninjaPath -Value $sb.ToString() -Encoding ASCII
    & ninja -f $ninjaPath
    if ($LASTEXITCODE -ne 0) { throw "Ninja PhysX ARM64 build failed ($Config)" }
    foreach ($t in $targets) { Assert-StaticMtLib $t }
}

function Stage-FreeImage {
    $vcpkgLib = "C:\vcpkg\installed\arm64-windows-static\lib"
    if (-not (Test-Path $vcpkgLib)) {
        throw "Missing $vcpkgLib. Run with -DownloadOnly (outside sandbox) first so vcpkg installs freeimage:arm64-windows-static."
    }
    $fiRelease = Join-Path $vcpkgLib "FreeImage.lib"
    if (-not (Test-Path $fiRelease)) {
        throw "Missing $fiRelease. Ensure freeimage:arm64-windows-static is installed."
    }
    $destSubdir = Join-Path $OutDir "freeimage_vcpkg"
    New-Item -ItemType Directory -Force -Path $destSubdir | Out-Null
    Copy-Item (Join-Path $vcpkgLib "*.lib") $destSubdir -Force
    Copy-Item $fiRelease (Join-Path $OutDir "FreeImageLib.lib") -Force
    Assert-StaticMtLib (Join-Path $OutDir "FreeImageLib.lib")
    $fiDebug = "C:\vcpkg\installed\arm64-windows-static\debug\lib\FreeImaged.lib"
    if (Test-Path $fiDebug) {
        $destDebugSub = Join-Path $OutDir "freeimage_vcpkg_debug"
        New-Item -ItemType Directory -Force -Path $destDebugSub | Out-Null
        Copy-Item "C:\vcpkg\installed\arm64-windows-static\debug\lib\*.lib" $destDebugSub -Force
        Copy-Item $fiDebug (Join-Path $OutDir "FreeImageLib_debug.lib") -Force
    }
}

function Stage-DxcAndAgility {
    $sdkBin = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\bin\*\arm64\dxcompiler.dll" | Sort-Object FullName -Descending | Select-Object -First 1
    $sdkLib = Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\Lib\*\um\arm64\dxcompiler.lib" | Sort-Object FullName -Descending | Select-Object -First 1
    if ($sdkBin -and $sdkLib) {
        $sdkBinDir = $sdkBin.DirectoryName
        Copy-Item (Join-Path $sdkBinDir "dxcompiler.dll") $OutDir -Force
        if (Test-Path (Join-Path $sdkBinDir "dxil.dll")) { Copy-Item (Join-Path $sdkBinDir "dxil.dll") $OutDir -Force }
        Copy-Item $sdkLib.FullName $OutDir -Force
        Write-Host "== Staged native ARM64 DXC from $sdkBinDir"
        $staged = $true
    }
    else {
        $staged = $false
        $dxcZip = Join-Path $WorkDir "dxc_arm64.zip"
        if (Test-Path $dxcZip) {
            $dxcExtract = Join-Path $WorkDir "dxc_extract"
            if (Test-Path $dxcExtract) { Remove-Item $dxcExtract -Recurse -Force }
            Expand-Archive -Path $dxcZip -DestinationPath $dxcExtract -Force
            $dll = Join-Path $dxcExtract "bin\arm64\dxcompiler.dll"
            $dxil = Join-Path $dxcExtract "bin\arm64\dxil.dll"
            $lib = Join-Path $dxcExtract "lib\arm64\dxcompiler.lib"
            if ((Test-Path $dll) -and (Test-Path $lib)) {
                Copy-Item $dll $OutDir -Force
                if (Test-Path $dxil) { Copy-Item $dxil $OutDir -Force }
                Copy-Item $lib $OutDir -Force
                $staged = $true
            }
        }
        if (-not $staged) {
            throw "No ARM64 dxcompiler.dll / dxcompiler.lib found in Windows SDK or downloaded archive"
        }
    }

    $nupkg = Join-Path $WorkDir "d3d12_agility.nupkg"
    if ((Test-Path $nupkg) -and -not (Test-Path (Join-Path $AgilityDir "bin\arm64\D3D12Core.dll"))) {
        $agExtract = Join-Path $WorkDir "agility_extract"
        if (Test-Path $agExtract) { Remove-Item $agExtract -Recurse -Force }
        Add-Type -AssemblyName System.IO.Compression.FileSystem
        [System.IO.Compression.ZipFile]::ExtractToDirectory($nupkg, $agExtract)
        New-Item -ItemType Directory -Force -Path (Join-Path $AgilityDir "include"), (Join-Path $AgilityDir "bin\arm64") | Out-Null
        Copy-Item (Join-Path $agExtract "build\native\include\*") (Join-Path $AgilityDir "include") -Recurse -Force
        Copy-Item (Join-Path $agExtract "build\native\bin\arm64\*") (Join-Path $AgilityDir "bin\arm64") -Recurse -Force
        Set-Content -Path (Join-Path $AgilityDir "version.txt") -Value $AgilityVersion -NoNewline
    }

    $coreDll = Join-Path $AgilityDir "bin\arm64\D3D12Core.dll"
    if (Test-Path $coreDll) {
        $hdr = & dumpbin /headers $coreDll 2>$null | Out-String
        if ($hdr -notmatch "ARM64") { throw "$coreDll is not ARM64!" }
        Write-Host "== Verified ARM64 Agility SDK D3D12Core.dll"
    }
}

if (-not $BuildOnly) {
    Invoke-FetchAll
}
if ($DownloadOnly) {
    Write-Host "== DownloadOnly complete."
    exit 0
}

Initialize-Arm64MsvcEnv

Invoke-Step "sdl_arm64_rel" { Build-Sdl "Release" "" }
Invoke-Step "assimp_arm64_rel" { Build-Assimp "Release" "" }
Invoke-Step "freetype_arm64_rel" { Build-FreeType "Release" "" }
Invoke-Step "openxr_arm64_rel" { Build-OpenXr "Release" "" }
Invoke-Step "lua_arm64_rel" { Build-Lua "Release" "" }
Invoke-Step "physx_arm64_rel" { Build-PhysX "Release" "" }
Invoke-Step "freeimage_arm64" { Stage-FreeImage }
Invoke-Step "dxc_agility_arm64" { Stage-DxcAndAgility }

if ($IncludeDebug) {
    Invoke-Step "sdl_arm64_dbg" { Build-Sdl "Debug" "_debug" }
    Invoke-Step "assimp_arm64_dbg" { Build-Assimp "Debug" "_debug" }
    Invoke-Step "freetype_arm64_dbg" { Build-FreeType "Debug" "_debug" }
    Invoke-Step "openxr_arm64_dbg" { Build-OpenXr "Debug" "_debug" }
    Invoke-Step "lua_arm64_dbg" { Build-Lua "Debug" "_debug" }
    Invoke-Step "physx_arm64_dbg" { Build-PhysX "Debug" "_debug" }
}

Write-Host "== Windows ARM64 dependencies complete in $OutDir"
