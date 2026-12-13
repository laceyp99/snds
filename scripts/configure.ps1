<#
.SYNOPSIS
    Configures the SNDS CMake build tree in build\ (Visual Studio 2022, x64).
.DESCRIPTION
    The first configure on a computer downloads the pinned JUCE archive and installs it into
    %LOCALAPPDATA%\snds-build, which takes about a minute once. The first build of each configuration
    adds the compiled JUCE library there. Every later clone or worktree reuses both and configures in a
    few seconds. Later runs reuse the build tree.
#>
param()

. "$PSScriptRoot\common.ps1"
trap { Write-Host "configure failed: $($_.Exception.Message)" -ForegroundColor Red; exit 1 }

$cmake = Get-CMake

Write-Step 'Configuring build\ (Visual Studio 17 2022, x64)'
Invoke-Native $cmake @('-S', $SndsRepoRoot, '-B', $SndsBuildDir, '-G', 'Visual Studio 17 2022', '-A', 'x64')
exit 0
