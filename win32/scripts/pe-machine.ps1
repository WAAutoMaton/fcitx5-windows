function Get-PeMachine {
    param([Parameter(Mandatory)][string]$Path)
    $stream = [IO.File]::OpenRead($Path)
    $reader = New-Object IO.BinaryReader($stream)
    try {
        if ($stream.Length -lt 64 -or $reader.ReadUInt16() -ne 0x5a4d) { throw "Invalid PE image: $Path" }
        $stream.Position = 0x3c
        $offset = $reader.ReadUInt32()
        if ($offset -lt 64 -or $offset -gt $stream.Length - 24) { throw "Invalid PE header: $Path" }
        $stream.Position = $offset
        if ($reader.ReadUInt32() -ne 0x4550) { throw "Invalid PE signature: $Path" }
        return $reader.ReadUInt16()
    } finally { $reader.Dispose() }
}

function Test-PeArm64X {
    param([Parameter(Mandatory)][string]$Path)
    $stream = [IO.File]::OpenRead($Path)
    $reader = New-Object IO.BinaryReader($stream)
    try {
        if ($stream.Length -lt 64 -or $reader.ReadUInt16() -ne 0x5a4d) { return $false }
        $stream.Position = 0x3c
        $peOffset = [int64]$reader.ReadUInt32()
        if ($peOffset -lt 64 -or $peOffset + 24 -gt $stream.Length) { return $false }
        $stream.Position = $peOffset
        if ($reader.ReadUInt32() -ne 0x4550) { return $false }
        $machine = $reader.ReadUInt16()
        if ($machine -ne 0xaa64) { return $false }
        $sectionCount = $reader.ReadUInt16()
        $stream.Position = $peOffset + 20
        $optionalSize = $reader.ReadUInt16()
        $optionalStart = $peOffset + 24
        if ($optionalSize -lt 200 -or $optionalStart + $optionalSize -gt $stream.Length) { return $false }
        $stream.Position = $optionalStart
        if ($reader.ReadUInt16() -ne 0x020b) { return $false }
        $stream.Position = $optionalStart + 108
        $dataDirCount = $reader.ReadUInt32()
        if ($dataDirCount -le 10) { return $false }
        # IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG = index 10 (offset 112 + 10 * 8 = 192).
        $stream.Position = $optionalStart + 192
        $loadConfigRva = [int64]$reader.ReadUInt32()
        $loadConfigSize = [int64]$reader.ReadUInt32()
        if ($loadConfigRva -eq 0 -or $loadConfigSize -lt 0xe6) { return $false }

        $sectionTableStart = $optionalStart + $optionalSize
        if ($sectionTableStart + ($sectionCount * 40) -gt $stream.Length) { return $false }
        $sections = New-Object System.Collections.Generic.List[object]
        $loadConfigFileOffset = -1L
        for ($i = 0; $i -lt $sectionCount; $i++) {
            $pos = $sectionTableStart + ($i * 40)
            $stream.Position = $pos + 8
            $virtualSize = [int64]$reader.ReadUInt32()
            $virtualAddress = [int64]$reader.ReadUInt32()
            $rawSize = [int64]$reader.ReadUInt32()
            $rawPointer = [int64]$reader.ReadUInt32()
            $sections.Add([pscustomobject]@{
                VirtualSize = $virtualSize
                VirtualAddress = $virtualAddress
                RawSize = $rawSize
                RawPointer = $rawPointer
            })
            $span = [Math]::Max($virtualSize, $rawSize)
            if ($loadConfigFileOffset -lt 0 -and
                $loadConfigRva -ge $virtualAddress -and
                $loadConfigRva -lt ($virtualAddress + $span)) {
                $delta = $loadConfigRva - $virtualAddress
                if ($delta + 0xe6 -le $rawSize) {
                    $loadConfigFileOffset = $rawPointer + $delta
                }
            }
        }
        if ($loadConfigFileOffset -lt 0 -or $loadConfigFileOffset + 0xe6 -gt $stream.Length) { return $false }
        $stream.Position = $loadConfigFileOffset
        $structSize = [int64]$reader.ReadUInt32()
        if ($structSize -lt 0xe6) { return $false }
        $stream.Position = $loadConfigFileOffset + 0xe0
        $dvrtOffset = [int64]$reader.ReadUInt32()
        $dvrtSection = [int]$reader.ReadUInt16()
        if ($dvrtSection -lt 1 -or $dvrtSection -gt $sections.Count) { return $false }
        $targetSection = $sections[$dvrtSection - 1]
        if ($dvrtOffset + 8 -gt $targetSection.RawSize) { return $false }
        $dvrtPos = $targetSection.RawPointer + $dvrtOffset
        if ($dvrtPos + 8 -gt $stream.Length) { return $false }
        $stream.Position = $dvrtPos
        $version = $reader.ReadUInt32()
        $tableSize = [int64]$reader.ReadUInt32()
        $cursor = $dvrtPos + 8
        $end = $cursor + $tableSize
        if ($end -gt $stream.Length -or $end -gt ($targetSection.RawPointer + $targetSection.RawSize)) {
            return $false
        }
        if ($version -eq 1) {
            while ($cursor + 12 -le $end) {
                $stream.Position = $cursor
                $symbol = $reader.ReadUInt64()
                $relocSize = [int64]$reader.ReadUInt32()
                if ($cursor + 12 + $relocSize -gt $end) { return $false }
                # IMAGE_DYNAMIC_RELOCATION_ARM64X == 6.
                if ($symbol -eq 6 -and $relocSize -gt 0) { return $true }
                $cursor += 12 + $relocSize
            }
        } elseif ($version -eq 2) {
            while ($cursor + 24 -le $end) {
                $stream.Position = $cursor
                $headerSize = [int64]$reader.ReadUInt32()
                $fixupSize = [int64]$reader.ReadUInt32()
                $symbol = $reader.ReadUInt64()
                if ($headerSize -lt 24 -or $cursor + $headerSize + $fixupSize -gt $end) { return $false }
                if ($symbol -eq 6 -and $fixupSize -gt 0) { return $true }
                $cursor += $headerSize + $fixupSize
            }
        }
        return $false
    } finally { $reader.Dispose() }
}

function Assert-PeMachine {
    param([string]$Path, [ValidateSet('x86', 'x64', 'arm64', 'arm64x')][string]$Architecture)
    $arch = $Architecture.ToLowerInvariant()
    $expected = switch ($arch) {
        'x86' { 0x14c }
        'arm64' { 0xaa64 }
        'arm64x' { 0xaa64 }
        default { 0x8664 }
    }
    $actual = Get-PeMachine $Path
    if ($actual -ne $expected) {
        throw ('PE machine mismatch: {0}; expected {1} (0x{2:x4}), got 0x{3:x4}' -f $Path, $Architecture, $expected, $actual)
    }
    if ($arch -eq 'arm64x' -and !(Test-PeArm64X $Path)) {
        throw "PE image is not ARM64X (missing ARM64X dynamic relocation table): $Path"
    }
}
