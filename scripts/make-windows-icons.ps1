# make-windows-icons.ps1 - make the Windows icons from the Mac app's icon.
#
#   scripts\make-windows-icons.ps1
#
# Reads resources\macos\AppIcon.icns, takes its largest picture, and writes
# resources\Flurry.ico (16 to 256 px) and resources\small.ico (16 to 32 px), so the
# Windows .scr shows the same artwork as the Mac app (Luke, 2026-12-24). Until then
# both were Visual Studio's stock template icon, carried over from Flurry32.
#
# A Mac icon keeps a transparent margin around its rounded square, with a soft shadow
# below it. Windows icons fill their square, so the margin is trimmed: the picture is
# cropped to a square around the pixels at least AlphaThreshold opaque, which is the
# rounded square itself and not its shadow. Each size is drawn from the full-size
# picture with high-quality bicubic filtering and stored as PNG, which Windows has read
# in icons since Vista. Two pictures are also written beside the repository, in
# ..\staging, for a look before committing: icon-preview.png, the 256 px icon as built,
# and icon-source.png, the Mac picture untrimmed at the same size.
#
# Run with: powershell -ExecutionPolicy Bypass -File scripts\make-windows-icons.ps1
# Kept to ASCII, like build-windows.ps1: Windows PowerShell 5.1 reads a script without
# a byte-order mark in the ANSI code page. (C12.19.2026b, 2026-12-24)

param(
    [int]$AlphaThreshold = 128
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing

$Repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..')).Path
$Staging = Join-Path (Split-Path -Parent $Repo) 'staging'
$icns = Join-Path $Repo 'resources\macos\AppIcon.icns'
$bytes = [System.IO.File]::ReadAllBytes($icns)

function Read-BE32([byte[]]$b, [int]$o) {
    return ([int]$b[$o] -shl 24) -bor ([int]$b[$o + 1] -shl 16) -bor ([int]$b[$o + 2] -shl 8) -bor [int]$b[$o + 3]
}

# The .icns: "icns", its length, then entries of a four-letter type, a length that
# counts the eight bytes of type and length, and the data. The PNG entries are kept.
if ([System.Text.Encoding]::ASCII.GetString($bytes, 0, 4) -ne 'icns') { throw "$icns is not an .icns file." }
$src = $null
$pos = 8
while ($pos + 8 -le $bytes.Length) {
    $type = [System.Text.Encoding]::ASCII.GetString($bytes, $pos, 4)
    $len = Read-BE32 $bytes ($pos + 4)
    if ($len -lt 8 -or $pos + $len -gt $bytes.Length) { break }
    if ($len -gt 16 -and $bytes[$pos + 8] -eq 0x89 -and $bytes[$pos + 9] -eq 0x50 -and
        $bytes[$pos + 10] -eq 0x4E -and $bytes[$pos + 11] -eq 0x47) {
        $ms = New-Object System.IO.MemoryStream($bytes, ($pos + 8), ($len - 8))
        $img = [System.Drawing.Image]::FromStream($ms)
        if (-not $src -or $img.Width -gt $src.Width) {
            if ($src) { $src.Dispose() }
            $src = New-Object System.Drawing.Bitmap($img)   # a copy, independent of the stream
            Write-Host "==> $type is $($img.Width) x $($img.Height)"
        }
        $img.Dispose()
        $ms.Dispose()
    }
    $pos += $len
}
if (-not $src) { throw "$icns holds no PNG picture." }
Write-Host "==> Using the $($src.Width) x $($src.Height) picture"

# The rounded square's bounds: the pixels at least AlphaThreshold opaque.
$w = $src.Width
$h = $src.Height
$lockRect = New-Object System.Drawing.Rectangle(0, 0, $w, $h)
$bits = $src.LockBits($lockRect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly,
                      [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
$stride = $bits.Stride
$buf = New-Object byte[] ($stride * $h)
[System.Runtime.InteropServices.Marshal]::Copy($bits.Scan0, $buf, 0, $buf.Length)
$src.UnlockBits($bits)
$minX = $w; $minY = $h; $maxX = -1; $maxY = -1
for ($y = 0; $y -lt $h; $y++) {
    $row = $y * $stride
    for ($x = 0; $x -lt $w; $x++) {
        if ($buf[$row + $x * 4 + 3] -ge $AlphaThreshold) {
            if ($x -lt $minX) { $minX = $x }
            if ($x -gt $maxX) { $maxX = $x }
            if ($y -lt $minY) { $minY = $y }
            if ($y -gt $maxY) { $maxY = $y }
        }
    }
}
if ($maxX -lt 0) {
    $crop = New-Object System.Drawing.Rectangle(0, 0, $w, $h)
    Write-Host "==> No pixel is $AlphaThreshold opaque: the whole picture is used"
} else {
    $side = [Math]::Max($maxX - $minX + 1, $maxY - $minY + 1)
    $cx = ($minX + $maxX + 1) / 2.0
    $cy = ($minY + $maxY + 1) / 2.0
    $cropX = [Math]::Max(0, [int][Math]::Round($cx - $side / 2.0))
    $cropY = [Math]::Max(0, [int][Math]::Round($cy - $side / 2.0))
    $side = [Math]::Min($side, [Math]::Min($w - $cropX, $h - $cropY))
    $crop = New-Object System.Drawing.Rectangle($cropX, $cropY, $side, $side)
    Write-Host "==> The rounded square is $($maxX - $minX + 1) x $($maxY - $minY + 1) at ($minX, $minY); cropping to $side x $side at ($cropX, $cropY)"
}

# One size, as PNG bytes. TileFlipXY keeps the filter from pulling in transparent black
# from outside the crop, which would darken the edges.
function New-IconPng([System.Drawing.Bitmap]$from, [System.Drawing.Rectangle]$area, [int]$size) {
    $bmp = New-Object System.Drawing.Bitmap($size, $size, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.InterpolationMode  = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode    = [System.Drawing.Drawing2D.PixelOffsetMode]::HighQuality
    $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
    $g.SmoothingMode      = [System.Drawing.Drawing2D.SmoothingMode]::HighQuality
    $g.Clear([System.Drawing.Color]::Transparent)
    $attrs = New-Object System.Drawing.Imaging.ImageAttributes
    $attrs.SetWrapMode([System.Drawing.Drawing2D.WrapMode]::TileFlipXY)
    $dest = New-Object System.Drawing.Rectangle(0, 0, $size, $size)
    $g.DrawImage($from, $dest, $area.X, $area.Y, $area.Width, $area.Height, [System.Drawing.GraphicsUnit]::Pixel, $attrs)
    $g.Dispose()
    $attrs.Dispose()
    $out = New-Object System.IO.MemoryStream
    $bmp.Save($out, [System.Drawing.Imaging.ImageFormat]::Png)
    $bmp.Dispose()
    return ,$out.ToArray()
}

# An .ico: a six-byte header, a sixteen-byte entry per size (256 is written as 0), then
# each size's PNG.
function Write-Ico([string]$path, [int[]]$sizes) {
    $images = @()
    foreach ($s in $sizes) { $images += ,(New-IconPng $src $crop $s) }
    $out = New-Object System.IO.MemoryStream
    $wr = New-Object System.IO.BinaryWriter($out)
    $wr.Write([UInt16]0)
    $wr.Write([UInt16]1)
    $wr.Write([UInt16]$sizes.Count)
    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $dim = if ($sizes[$i] -ge 256) { 0 } else { $sizes[$i] }
        $wr.Write([byte]$dim)
        $wr.Write([byte]$dim)
        $wr.Write([byte]0)          # no palette
        $wr.Write([byte]0)          # reserved
        $wr.Write([UInt16]1)        # planes
        $wr.Write([UInt16]32)       # bits per pixel
        $wr.Write([UInt32]$images[$i].Length)
        $wr.Write([UInt32]$offset)
        $offset += $images[$i].Length
    }
    foreach ($img in $images) { $wr.Write([byte[]]$img) }
    $wr.Flush()
    [System.IO.File]::WriteAllBytes($path, $out.ToArray())
    $wr.Dispose()
    Write-Host "==> Wrote $path ($($sizes -join ', ') px)"
}

Write-Ico (Join-Path $Repo 'resources\Flurry.ico') @(16, 20, 24, 32, 40, 48, 64, 96, 128, 256)
Write-Ico (Join-Path $Repo 'resources\small.ico') @(16, 20, 24, 32)

if (Test-Path $Staging) {
    [System.IO.File]::WriteAllBytes((Join-Path $Staging 'icon-preview.png'), (New-IconPng $src $crop 256))
    $whole = New-Object System.Drawing.Rectangle(0, 0, $w, $h)
    [System.IO.File]::WriteAllBytes((Join-Path $Staging 'icon-source.png'), (New-IconPng $src $whole 256))
    Write-Host "==> Previews in $Staging (icon-preview.png as built, icon-source.png untrimmed)"
}
$src.Dispose()
