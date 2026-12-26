# Deterministic zero-dependency icon generator for emjstool (Plan C).
# Generates:
#   - 6 EmEditor toolbar BMPs: src/res/icons/toolbar_{16,24}_{default,hot,bw}.bmp
#   - 46 multi-frame menu ICOs (16/24/32px 32bpp Straight Alpha DIB + 1bpp AND mask):
#       src/res/icons/light/<name>.ico  (23 files)
#       src/res/icons/dark/<name>.ico   (23 files)
#
# Run with PowerShell 7+:
#   pwsh -NoProfile -File tools/generate_icons.ps1 [-PreviewDir <dir>]

param(
    [string]$PreviewDir = ''
)

$ErrorActionPreference = 'Stop'
$OutputEncoding = [Console]::InputEncoding = [Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
Add-Type -AssemblyName System.Drawing

$repoRoot = Split-Path -Parent $PSScriptRoot
$iconRoot = Join-Path $repoRoot 'src\res\icons'
$lightDir = Join-Path $iconRoot 'light'
$darkDir  = Join-Path $iconRoot 'dark'
New-Item -ItemType Directory -Force -Path $iconRoot, $lightDir, $darkDir | Out-Null

# 4x supersampling factor for crisp anti-aliased straight-alpha rendering
$script:SS = 4

function ColorHex([string]$hex, [int]$alpha = 255) {
    $h = $hex.TrimStart('#')
    return [System.Drawing.Color]::FromArgb(
        $alpha,
        [Convert]::ToInt32($h.Substring(0, 2), 16),
        [Convert]::ToInt32($h.Substring(2, 2), 16),
        [Convert]::ToInt32($h.Substring(4, 2), 16)
    )
}

function New-RoundedRectPath([float]$x, [float]$y, [float]$w, [float]$h, [float]$r) {
    $path = New-Object System.Drawing.Drawing2D.GraphicsPath
    $d = [math]::Min($r * 2, [math]::Min($w, $h))
    if ($d -le 0.01) {
        $path.AddRectangle([System.Drawing.RectangleF]::new($x, $y, $w, $h))
        return $path
    }
    $path.AddArc($x, $y, $d, $d, 180, 90)
    $path.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $path.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $path.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $path.CloseFigure()
    return $path
}

function New-PenR([System.Drawing.Color]$color, [float]$width, [switch]$Square) {
    $pen = New-Object System.Drawing.Pen($color, $width)
    if ($Square) {
        $pen.StartCap = [System.Drawing.Drawing2D.LineCap]::Square
        $pen.EndCap = [System.Drawing.Drawing2D.LineCap]::Square
        $pen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Miter
    } else {
        $pen.StartCap = [System.Drawing.Drawing2D.LineCap]::Round
        $pen.EndCap = [System.Drawing.Drawing2D.LineCap]::Round
        $pen.LineJoin = [System.Drawing.Drawing2D.LineJoin]::Round
    }
    return $pen
}

function New-HiCanvas([int]$targetSize) {
    $hi = $targetSize * $script:SS
    $bmp = New-Object System.Drawing.Bitmap($hi, $hi, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.Clear([System.Drawing.Color]::Transparent)
    $g.SmoothingMode = [System.Drawing.Drawing2D.SmoothingMode]::AntiAlias
    $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
    $g.PixelOffsetMode = [System.Drawing.Drawing2D.PixelOffsetMode]::Half
    $g.CompositingQuality = [System.Drawing.Drawing2D.CompositingQuality]::HighQuality
    $g.TextRenderingHint = [System.Drawing.Text.TextRenderingHint]::AntiAliasGridFit
    return @{ Bmp = $bmp; G = $g; Hi = $hi; Target = $targetSize }
}

# Alpha-weighted box downsample from (4N x 4N) to (N x N) Straight Alpha BGRA (top-down)
function Downsample-StraightAlpha($hiBmp, [int]$n) {
    $s = $script:SS
    $rect = New-Object System.Drawing.Rectangle(0, 0, $hiBmp.Width, $hiBmp.Height)
    $data = $hiBmp.LockBits($rect, [System.Drawing.Imaging.ImageLockMode]::ReadOnly, [System.Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $hiBytes = New-Object byte[] ($data.Stride * $hiBmp.Height)
    [System.Runtime.InteropServices.Marshal]::Copy($data.Scan0, $hiBytes, 0, $hiBytes.Length)
    $hiBmp.UnlockBits($data)

    $out = New-Object byte[] ($n * $n * 4)
    $samples = $s * $s
    for ($y = 0; $y -lt $n; $y++) {
        for ($x = 0; $x -lt $n; $x++) {
            [double]$sumA = 0; [double]$sumR = 0; [double]$sumG = 0; [double]$sumB = 0
            for ($sy = 0; $sy -lt $s; $sy++) {
                $rowOff = ($y * $s + $sy) * $data.Stride
                for ($sx = 0; $sx -lt $s; $sx++) {
                    $idx = $rowOff + ($x * $s + $sx) * 4
                    $a = $hiBytes[$idx + 3]
                    if ($a -gt 0) {
                        $sumA += $a
                        $sumB += $hiBytes[$idx]     * $a
                        $sumG += $hiBytes[$idx + 1] * $a
                        $sumR += $hiBytes[$idx + 2] * $a
                    }
                }
            }
            $outIdx = ($y * $n + $x) * 4
            $finalA = [int][math]::Round($sumA / $samples)
            if ($finalA -le 0) {
                $out[$outIdx] = 0; $out[$outIdx + 1] = 0; $out[$outIdx + 2] = 0; $out[$outIdx + 3] = 0
            } else {
                $out[$outIdx]     = [byte][math]::Min(255, [math]::Max(0, [int][math]::Round($sumB / $sumA)))
                $out[$outIdx + 1] = [byte][math]::Min(255, [math]::Max(0, [int][math]::Round($sumG / $sumA)))
                $out[$outIdx + 2] = [byte][math]::Min(255, [math]::Max(0, [int][math]::Round($sumR / $sumA)))
                $out[$outIdx + 3] = [byte][math]::Min(255, [math]::Max(0, $finalA))
            }
        }
    }
    return $out
}

# Build strict 40-byte BITMAPINFOHEADER 32bpp BI_RGB bottom-up BMP (1078B for 16x16, 2358B for 24x24)
function Write-Bmp32StraightAlpha([string]$path, [int]$n, [byte[]]$bgraTopDown) {
    $imgBytes = $n * $n * 4
    $fileSize = 14 + 40 + $imgBytes
    $ms = New-Object System.IO.MemoryStream($fileSize)
    $bw = New-Object System.IO.BinaryWriter($ms)

    # BITMAPFILEHEADER (14 bytes)
    $bw.Write([byte]0x42); $bw.Write([byte]0x4D)
    $bw.Write([int32]$fileSize)
    $bw.Write([int16]0); $bw.Write([int16]0)
    $bw.Write([int32]54)

    # BITMAPINFOHEADER (40 bytes)
    $bw.Write([int32]40)
    $bw.Write([int32]$n)
    $bw.Write([int32]$n)   # bottom-up
    $bw.Write([int16]1)
    $bw.Write([int16]32)
    $bw.Write([int32]0)    # BI_RGB
    $bw.Write([int32]$imgBytes)
    $bw.Write([int32]0); $bw.Write([int32]0)
    $bw.Write([int32]0); $bw.Write([int32]0)

    $rowBytes = $n * 4
    for ($y = $n - 1; $y -ge 0; $y--) {
        $bw.Write($bgraTopDown, $y * $rowBytes, $rowBytes)
    }
    $bw.Flush()
    [System.IO.File]::WriteAllBytes($path, $ms.ToArray())
    $bw.Dispose(); $ms.Dispose()
}

# Build 32bpp DIB + 1bpp AND mask frame payload for multi-frame .ico
function Build-IcoFrame([int]$n, [byte[]]$bgraTopDown) {
    $andStride = [int]([math]::Floor(($n + 31) / 32) * 4)
    $xorSize = $n * $n * 4
    $andSize = $n * $andStride
    $imgSize = $xorSize + $andSize

    $ms = New-Object System.IO.MemoryStream(40 + $imgSize)
    $bw = New-Object System.IO.BinaryWriter($ms)

    # BITMAPINFOHEADER (biHeight = 2*N for XOR + AND mask)
    $bw.Write([int32]40)
    $bw.Write([int32]$n)
    $bw.Write([int32]($n * 2))
    $bw.Write([int16]1)
    $bw.Write([int16]32)
    $bw.Write([int32]0)
    $bw.Write([int32]$imgSize)
    $bw.Write([int32]0); $bw.Write([int32]0)
    $bw.Write([int32]0); $bw.Write([int32]0)

    # XOR pixels (bottom-up)
    $rowBytes = $n * 4
    for ($y = $n - 1; $y -ge 0; $y--) {
        $bw.Write($bgraTopDown, $y * $rowBytes, $rowBytes)
    }

    # AND mask (bottom-up, bit=1 means transparent where alpha == 0)
    for ($y = $n - 1; $y -ge 0; $y--) {
        $maskRow = New-Object byte[] $andStride
        for ($x = 0; $x -lt $n; $x++) {
            $a = $bgraTopDown[($y * $n + $x) * 4 + 3]
            if ($a -eq 0) {
                $byteIdx = [int][math]::Floor($x / 8)
                $bitIdx = 7 - ($x % 8)
                $maskRow[$byteIdx] = [byte]($maskRow[$byteIdx] -bor (1 -shl $bitIdx))
            }
        }
        $bw.Write($maskRow, 0, $andStride)
    }

    $bw.Flush()
    $bytes = $ms.ToArray()
    $bw.Dispose(); $ms.Dispose()
    return $bytes
}

function Write-MultiFrameIco([string]$path, [hashtable]$framesBySize) {
    $sizes = @($framesBySize.Keys | Sort-Object)
    $payloads = @()
    foreach ($sz in $sizes) {
        $payloads += ,(Build-IcoFrame $sz $framesBySize[$sz])
    }

    $ms = New-Object System.IO.MemoryStream
    $bw = New-Object System.IO.BinaryWriter($ms)

    # ICONDIR (6 bytes)
    $bw.Write([int16]0)
    $bw.Write([int16]1) # type 1 = ICO
    $bw.Write([int16]$sizes.Count)

    $offset = 6 + 16 * $sizes.Count
    for ($i = 0; $i -lt $sizes.Count; $i++) {
        $sz = $sizes[$i]
        $pl = $payloads[$i]
        $bDim = if ($sz -ge 256) { [byte]0 } else { [byte]$sz }
        $bw.Write($bDim)          # bWidth
        $bw.Write($bDim)          # bHeight
        $bw.Write([byte]0)        # bColorCount
        $bw.Write([byte]0)        # bReserved
        $bw.Write([int16]1)       # wPlanes
        $bw.Write([int16]32)      # wBitCount
        $bw.Write([int32]$pl.Length)
        $bw.Write([int32]$offset)
        $offset += $pl.Length
    }
    foreach ($pl in $payloads) {
        $bw.Write($pl, 0, $pl.Length)
    }

    $bw.Flush()
    [System.IO.File]::WriteAllBytes($path, $ms.ToArray())
    $bw.Dispose(); $ms.Dispose()
}

# ------------------------------------------------------------------------------
# EmEditor Toolbar 6-State Badges (16x16 & 24x24, independently tuned per size)
# ------------------------------------------------------------------------------
function Draw-ToolbarBadge($g, [int]$n, [string]$state) {
    $hi = $n * $script:SS
    $u = $hi / 24.0   # 24-unit coordinate system

    $topHex = '#4338CA'; $botHex = '#1E3A8A'; $borderHex = '#A5B4FC'; $borderA = 115; $dotHex = '#FBBF24'; $braceHex = '#FFFFFF'
    if ($state -eq 'hot') {
        $topHex = '#6366F1'; $botHex = '#2563EB'; $borderHex = '#DBEAFE'; $borderA = 180; $dotHex = '#FDE047'; $braceHex = '#FFFFFF'
    } elseif ($state -eq 'bw') {
        $topHex = '#94A3B8'; $botHex = '#64748B'; $borderHex = '#E2E8F0'; $borderA = 110; $dotHex = '#E2E8F0'; $braceHex = '#F1F5F9'
    }

    $pad = if ($n -eq 16) { 1.5 * $u } else { 1.4 * $u }
    $size = $hi - $pad * 2
    $rad = if ($n -eq 16) { 4.2 * $u } else { 4.8 * $u }

    $rect = [System.Drawing.RectangleF]::new($pad, $pad, $size, $size)
    $path = New-RoundedRectPath $rect.X $rect.Y $rect.Width $rect.Height $rad
    $brush = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
        $rect, (ColorHex $topHex), (ColorHex $botHex),
        [System.Drawing.Drawing2D.LinearGradientMode]::Vertical
    )
    $g.FillPath($brush, $path)
    $brush.Dispose()

    # Subtle top-half glass sheen for native EmEditor 21 toolbar depth (24px+)
    if ($n -ge 24 -and $state -ne 'bw') {
        $sheenPath = New-RoundedRectPath ($pad + 1.0 * $u) ($pad + 0.9 * $u) ($size - 2.0 * $u) ($size * 0.42) ($rad * 0.72)
        $sheenBrush = New-Object System.Drawing.Drawing2D.LinearGradientBrush(
            [System.Drawing.RectangleF]::new($pad, $pad, $size, $size * 0.45),
            (ColorHex '#FFFFFF' 42), (ColorHex '#FFFFFF' 0),
            [System.Drawing.Drawing2D.LinearGradientMode]::Vertical
        )
        $g.FillPath($sheenBrush, $sheenPath)
        $sheenBrush.Dispose(); $sheenPath.Dispose()
    }

    # Crisp inner rim for separation on light, dark, and hovered toolbar buttons
    $bPen = New-PenR (ColorHex $borderHex $borderA) $(if ($n -eq 16) { 1.0 * $u } else { 0.95 * $u })
    $bPath = New-RoundedRectPath ($pad + 0.45 * $u) ($pad + 0.45 * $u) ($size - 0.9 * $u) ($size - 0.9 * $u) ($rad * 0.92)
    $g.DrawPath($bPen, $bPath)
    $bPen.Dispose(); $bPath.Dispose()
    $path.Dispose()

    # Crisp curly braces { }
    $strokeW = if ($n -eq 16) { 2.05 * $u } else { 1.85 * $u }
    $bracePen = New-PenR (ColorHex $braceHex) $strokeW

    # Classic typographic curly braces { } (straight vertical stems + rounded hooks + center point)
    $leftBrace = New-Object System.Drawing.Drawing2D.GraphicsPath
    $leftBrace.AddArc(7.2*$u, 5.6*$u, 3.2*$u, 3.2*$u, 270, -90)   # top hook -> (7.2, 7.2)
    $leftBrace.AddLine(7.2*$u, 7.2*$u, 7.2*$u, 10.6*$u)           # upper stem
    $leftBrace.AddLine(7.2*$u, 10.6*$u, 5.2*$u, 12.0*$u)          # point out
    $leftBrace.AddLine(5.2*$u, 12.0*$u, 7.2*$u, 13.4*$u)          # point in
    $leftBrace.AddLine(7.2*$u, 13.4*$u, 7.2*$u, 16.8*$u)          # lower stem
    $leftBrace.AddArc(7.2*$u, 15.2*$u, 3.2*$u, 3.2*$u, 180, -90)  # bottom hook -> (8.8, 18.4)
    $g.DrawPath($bracePen, $leftBrace)
    $leftBrace.Dispose()

    $rightBrace = New-Object System.Drawing.Drawing2D.GraphicsPath
    $rightBrace.AddArc(13.6*$u, 5.6*$u, 3.2*$u, 3.2*$u, 270, 90)  # top hook -> (16.8, 7.2)
    $rightBrace.AddLine(16.8*$u, 7.2*$u, 16.8*$u, 10.6*$u)        # upper stem
    $rightBrace.AddLine(16.8*$u, 10.6*$u, 18.8*$u, 12.0*$u)       # point out
    $rightBrace.AddLine(18.8*$u, 12.0*$u, 16.8*$u, 13.4*$u)       # point in
    $rightBrace.AddLine(16.8*$u, 13.4*$u, 16.8*$u, 16.8*$u)       # lower stem
    $rightBrace.AddArc(13.6*$u, 15.2*$u, 3.2*$u, 3.2*$u, 0, 90)   # bottom hook -> (15.2, 18.4)
    $g.DrawPath($bracePen, $rightBrace)
    $rightBrace.Dispose()
    $bracePen.Dispose()

    # Center amber gold dot
    $dotR = if ($n -eq 16) { 2.0 * $u } else { 1.8 * $u }
    $dotBrush = New-Object System.Drawing.SolidBrush((ColorHex $dotHex))
    $g.FillEllipse($dotBrush, (12.0 * $u - $dotR), (12.0 * $u - $dotR), $dotR * 2, $dotR * 2)
    $dotBrush.Dispose()
}

# ------------------------------------------------------------------------------
# Dual-Theme Fluent Duotone Palettes
#   Light: tuned for #F2F2F2 menu bg & #91C9F7 light-blue hover bar (>= 4.5:1)
#   Dark:  tuned for #202020 / #2B2B2B Very Dark menu bg (>= 6:1)
# ------------------------------------------------------------------------------
$palettes = @{
    light = @{
        primary   = '#1D4ED8'  # cobalt 700
        indigo    = '#4338CA'  # indigo 700
        cyan      = '#0369A1'  # sky 700
        teal      = '#0F766E'  # teal 700
        green     = '#047857'  # emerald 700
        amber     = '#B45309'  # amber 700
        gold      = '#A16207'  # yellow 700 (distinct MD5 warning hue)
        orange    = '#C2410C'  # orange 700
        violet    = '#6D28D9'  # violet 700
        magenta   = '#A21CAF'  # fuchsia 700
        slate     = '#475569'  # slate 600
        encBadge  = '#0369A1'  # encode NE arrow (cool deep blue)
        decBadge  = '#047857'  # decode SW arrow (deep emerald)
        badgeHalo = '#F2F2F2'  # subtle cutout backing for micro arrow
        tintA     = 42         # ~16% duotone fill alpha
    }
    dark = @{
        primary   = '#60A5FA'  # blue 400
        indigo    = '#818CF8'  # indigo 400
        cyan      = '#38BDF8'  # sky 400
        teal      = '#2DD4BF'  # teal 400
        green     = '#34D399'  # emerald 400
        amber     = '#FBBF24'  # amber 400
        gold      = '#FDE047'  # yellow 300 (distinct MD5 warning hue)
        orange    = '#FB923C'  # orange 400
        violet    = '#C084FC'  # purple 400
        magenta   = '#E879F9'  # fuchsia 400
        slate     = '#94A3B8'  # slate 400
        encBadge  = '#38BDF8'  # encode NE arrow (bright sky)
        decBadge  = '#34D399'  # decode SW arrow (bright emerald)
        badgeHalo = '#202020'
        tintA     = 52         # ~20% duotone fill alpha on dark bg
    }
}

# Helper: crisp transparent-cutout directional badge (bottom-right) for Encode/Decode
# Uses CompositingMode.SourceCopy to punch a clean transparent halo around the arrow so
# it stays razor sharp on BOTH normal menu background and hover selection highlight!
function Draw-DirectionBadge($g, [int]$n, [string]$dir, $pal) {
    if ($dir -ne 'enc' -and $dir -ne 'dec') { return }
    $hi = $n * $script:SS
    $u = $hi / 24.0

    # Cutout circle behind arrow (transparent erase so hover highlight shines cleanly)
    $cx = 18.2 * $u; $cy = 18.2 * $u; $rHalo = 5.4 * $u
    $prevMode = $g.CompositingMode
    $g.CompositingMode = [System.Drawing.Drawing2D.CompositingMode]::SourceCopy
    $eraseBrush = New-Object System.Drawing.SolidBrush([System.Drawing.Color]::Transparent)
    $g.FillEllipse($eraseBrush, $cx - $rHalo, $cy - $rHalo, $rHalo * 2, $rHalo * 2)
    $eraseBrush.Dispose()
    $g.CompositingMode = $prevMode

    # Solid miniature circular badge + tiny crisp white directional arrow (Wait: or high-contrast colored arrow directly!)
    # Colored solid arrow inside transparent cutout gives cleaner Fluent weight than another filled circle!
    $colorHex = if ($dir -eq 'enc') { $pal.encBadge } else { $pal.decBadge }
    $sw = if ($n -eq 16) { 2.05 * $u } else { 1.85 * $u }
    $pen = New-PenR (ColorHex $colorHex) $sw

    if ($dir -eq 'enc') {
        # Up-right arrow (↗) = Encode / Outbound
        $g.DrawLine($pen, 15.1*$u, 21.1*$u, 21.0*$u, 15.2*$u)
        $g.DrawLine($pen, 17.0*$u, 15.0*$u, 21.2*$u, 15.0*$u)
        $g.DrawLine($pen, 21.2*$u, 15.0*$u, 21.2*$u, 19.2*$u)
    } else {
        # Down-left arrow (↙) = Decode / Inbound
        $g.DrawLine($pen, 21.1*$u, 15.1*$u, 15.2*$u, 21.0*$u)
        $g.DrawLine($pen, 15.0*$u, 17.0*$u, 15.0*$u, 21.2*$u)
        $g.DrawLine($pen, 15.0*$u, 21.2*$u, 19.2*$u, 21.2*$u)
    }
    $pen.Dispose()
}

# Helper: Fluent Duotone rounded label pill (64 / 0x / QP) with balanced visual weight
function Draw-DuotoneBadgeLabel($g, [int]$n, [string]$label, [string]$colorHex, [string]$dir, $pal) {
    $hi = $n * $script:SS
    $u = $hi / 24.0

    # When directional badge is present, shift badge slightly up-left for optical balance
    $bx = if ($dir) { 1.5 * $u } else { 2.0 * $u }
    $by = if ($dir) { 3.2 * $u } else { 4.2 * $u }
    $bw = if ($dir) { 18.8 * $u } else { 20.0 * $u }
    $bh = if ($dir) { 14.2 * $u } else { 15.6 * $u }
    $br = 3.2 * $u

    $path = New-RoundedRectPath $bx $by $bw $bh $br
    $fillBrush = New-Object System.Drawing.SolidBrush((ColorHex $colorHex $pal.tintA))
    $g.FillPath($fillBrush, $path)
    $fillBrush.Dispose()

    $strokeW = if ($n -eq 16) { 1.75 * $u } else { 1.55 * $u }
    $pen = New-PenR (ColorHex $colorHex) $strokeW
    $g.DrawPath($pen, $path)
    $pen.Dispose()
    $path.Dispose()

    # Crisp centered typography
    $fontPt = if ($dir) {
        if ($n -eq 16) { 8.4 * $u } else { 8.1 * $u }
    } else {
        if ($n -eq 16) { 8.8 * $u } else { 8.6 * $u }
    }
    $font = New-Object System.Drawing.Font('Segoe UI', $fontPt, [System.Drawing.FontStyle]::Bold, [System.Drawing.GraphicsUnit]::Pixel)
    $sf = New-Object System.Drawing.StringFormat
    $sf.Alignment = [System.Drawing.StringAlignment]::Center
    $sf.LineAlignment = [System.Drawing.StringAlignment]::Center
    $sf.FormatFlags = [System.Drawing.StringFormatFlags]::NoClip
    $txBrush = New-Object System.Drawing.SolidBrush((ColorHex $colorHex))
    $txRect = [System.Drawing.RectangleF]::new($bx - 0.5*$u, $by - 0.1*$u, $bw + 1.0*$u, $bh)
    $g.DrawString($label, $font, $txBrush, $txRect, $sf)
    $txBrush.Dispose(); $sf.Dispose(); $font.Dispose()

    if ($dir) { Draw-DirectionBadge $g $n $dir $pal }
}

# Helper: modern '#' hash glyph with color accent
function Draw-HashGlyph($g, [int]$n, [string]$vertHex, [string]$horzHex) {
    $hi = $n * $script:SS
    $u = $hi / 24.0
    $sw = if ($n -eq 16) { 2.1 * $u } else { 1.9 * $u }

    $penV = New-PenR (ColorHex $vertHex) $sw
    $g.DrawLine($penV, 9.8*$u, 3.6*$u, 7.3*$u, 20.4*$u)
    $g.DrawLine($penV, 16.7*$u, 3.6*$u, 14.2*$u, 20.4*$u)
    $penV.Dispose()

    $penH = New-PenR (ColorHex $horzHex) $sw
    $g.DrawLine($penH, 4.0*$u, 8.8*$u, 20.5*$u, 8.8*$u)
    $g.DrawLine($penH, 3.5*$u, 15.2*$u, 20.0*$u, 15.2*$u)
    $penH.Dispose()
}

# Define all 23 menu icon renderers
$menuIcons = [ordered]@{}

# 1. format (JSFormat): Crisp '{' + 3 indented code bars
$menuIcons['format'] = {
    param($g, $n, $pal)
    $u = ($n * $script:SS) / 24.0
    $sw = if ($n -eq 16) { 1.95 * $u } else { 1.75 * $u }
    $bPen = New-PenR (ColorHex $pal.indigo) $sw
    $bp = New-Object System.Drawing.Drawing2D.GraphicsPath
    $bp.AddArc(5.2*$u, 4.0*$u, 3.4*$u, 3.4*$u, 270, -90)
    $bp.AddLine(5.2*$u, 5.7*$u, 5.2*$u, 10.3*$u)
    $bp.AddLine(5.2*$u, 10.3*$u, 2.8*$u, 12.0*$u)
    $bp.AddLine(2.8*$u, 12.0*$u, 5.2*$u, 13.7*$u)
    $bp.AddLine(5.2*$u, 13.7*$u, 5.2*$u, 18.3*$u)
    $bp.AddArc(5.2*$u, 16.6*$u, 3.4*$u, 3.4*$u, 180, -90)
    $g.DrawPath($bPen, $bp)
    $bp.Dispose(); $bPen.Dispose()

    $l1 = New-PenR (ColorHex $pal.primary) $(if ($n -eq 16) { 2.4 * $u } else { 2.15 * $u })
    $l2 = New-PenR (ColorHex $pal.teal)    $(if ($n -eq 16) { 2.4 * $u } else { 2.15 * $u })
    $g.DrawLine($l1, 10.4*$u, 6.2*$u,  20.6*$u, 6.2*$u)
    $g.DrawLine($l2, 13.2*$u, 12.0*$u, 20.6*$u, 12.0*$u)
    $g.DrawLine($l1, 10.4*$u, 17.8*$u, 20.6*$u, 17.8*$u)
    $l1.Dispose(); $l2.Dispose()
}

# 2. sort (JSSort): Down arrow + 3 ascending bars
$menuIcons['sort'] = {
    param($g, $n, $pal)
    $u = ($n * $script:SS) / 24.0
    $aPen = New-PenR (ColorHex $pal.teal) $(if ($n -eq 16) { 2.0 * $u } else { 1.8 * $u })
    $g.DrawLine($aPen, 6.4*$u, 4.2*$u, 6.4*$u, 19.2*$u)
    $g.DrawLine($aPen, 3.0*$u, 15.8*$u, 6.4*$u, 19.5*$u)
    $g.DrawLine($aPen, 9.8*$u, 15.8*$u, 6.4*$u, 19.5*$u)
    $aPen.Dispose()

    $bw = if ($n -eq 16) { 2.4 * $u } else { 2.15 * $u }
    $p1 = New-PenR (ColorHex $pal.cyan)    $bw
    $p2 = New-PenR (ColorHex $pal.primary) $bw
    $p3 = New-PenR (ColorHex $pal.indigo)  $bw
    $g.DrawLine($p1, 13.0*$u, 6.2*$u,  16.4*$u, 6.2*$u)
    $g.DrawLine($p2, 13.0*$u, 12.0*$u, 18.8*$u, 12.0*$u)
    $g.DrawLine($p3, 13.0*$u, 17.8*$u, 21.0*$u, 17.8*$u)
    $p1.Dispose(); $p2.Dispose(); $p3.Dispose()
}

# 3. min (JSMin): Opposing amber inward arrows compressing compact indigo bar
$menuIcons['min'] = {
    param($g, $n, $pal)
    $u = ($n * $script:SS) / 24.0
    $barPen = New-PenR (ColorHex $pal.indigo) $(if ($n -eq 16) { 2.5 * $u } else { 2.2 * $u })
    $g.DrawLine($barPen, 12.0*$u, 4.0*$u, 12.0*$u, 20.0*$u)
    $barPen.Dispose()

    $aPen = New-PenR (ColorHex $pal.amber) $(if ($n -eq 16) { 1.95 * $u } else { 1.75 * $u })
    $g.DrawLine($aPen, 2.2*$u, 12.0*$u, 7.6*$u, 12.0*$u)
    $g.DrawLine($aPen, 5.2*$u, 8.6*$u,  8.2*$u, 12.0*$u)
    $g.DrawLine($aPen, 5.2*$u, 15.4*$u, 8.2*$u, 12.0*$u)

    $g.DrawLine($aPen, 21.8*$u, 12.0*$u, 16.4*$u, 12.0*$u)
    $g.DrawLine($aPen, 18.8*$u, 8.6*$u,  15.8*$u, 12.0*$u)
    $g.DrawLine($aPen, 18.8*$u, 15.4*$u, 15.8*$u, 12.0*$u)
    $aPen.Dispose()
}

# 4. tree (JSON TreeView): Fluent Duotone root + trunk + 2 indented child pills
$menuIcons['tree'] = {
    param($g, $n, $pal)
    $u = ($n * $script:SS) / 24.0
    $tPen = New-PenR (ColorHex $pal.slate) $(if ($n -eq 16) { 1.65 * $u } else { 1.4 * $u })
    $g.DrawLine($tPen, 5.5*$u, 7.8*$u, 5.5*$u, 18.0*$u)
    $g.DrawLine($tPen, 5.5*$u, 12.0*$u, 9.6*$u, 12.0*$u)
    $g.DrawLine($tPen, 5.5*$u, 18.0*$u, 9.6*$u, 18.0*$u)
    $tPen.Dispose()

    $sw = if ($n -eq 16) { 1.55 * $u } else { 1.35 * $u }
    $items = @(
        @{ x = 3.0; y = 3.4;  w = 8.4;  h = 4.2; c = $pal.indigo },
        @{ x = 9.8; y = 9.9;  w = 11.2; h = 4.2; c = $pal.teal   },
        @{ x = 9.8; y = 15.9; w = 8.8;  h = 4.2; c = $pal.cyan   }
    )
    foreach ($it in $items) {
        $p = New-RoundedRectPath ($it.x*$u) ($it.y*$u) ($it.w*$u) ($it.h*$u) (1.2*$u)
        $fb = New-Object System.Drawing.SolidBrush((ColorHex $it.c $pal.tintA))
        $g.FillPath($fb, $p); $fb.Dispose()
        $sp = New-PenR (ColorHex $it.c) $sw
        $g.DrawPath($sp, $p); $sp.Dispose(); $p.Dispose()
    }
}

# 5. time (Timestamp / Date): Fluent Duotone hollow clock ring + crisp hands (matches optical weight!)
$menuIcons['time'] = {
    param($g, $n, $pal)
    $u = ($n * $script:SS) / 24.0
    $rect = [System.Drawing.RectangleF]::new(3.0*$u, 3.0*$u, 18.0*$u, 18.0*$u)
    $fill = New-Object System.Drawing.SolidBrush((ColorHex $pal.green $pal.tintA))
    $g.FillEllipse($fill, $rect); $fill.Dispose()

    $sw = if ($n -eq 16) { 1.9 * $u } else { 1.65 * $u }
    $ringPen = New-PenR (ColorHex $pal.green) $sw
    $g.DrawEllipse($ringPen, $rect)
    $ringPen.Dispose()

    $hPen = New-PenR (ColorHex $pal.green) $(if ($n -eq 16) { 1.9 * $u } else { 1.65 * $u })
    $g.DrawLine($hPen, 12.0*$u, 12.0*$u, 12.0*$u, 7.0*$u)
    $g.DrawLine($hPen, 12.0*$u, 12.0*$u, 16.0*$u, 14.3*$u)
    $hPen.Dispose()
}

# 6-10. Hash family (root + cryptographic strength spectrum)
$menuIcons['hash']        = { param($g, $n, $pal) Draw-HashGlyph $g $n $pal.violet $pal.indigo }
$menuIcons['hash_md5']    = { param($g, $n, $pal) Draw-HashGlyph $g $n $pal.gold   $pal.gold   }
$menuIcons['hash_sha1']   = { param($g, $n, $pal) Draw-HashGlyph $g $n $pal.orange $pal.orange }
$menuIcons['hash_sha256'] = { param($g, $n, $pal) Draw-HashGlyph $g $n $pal.green  $pal.teal   }
$menuIcons['hash_sha512'] = { param($g, $n, $pal) Draw-HashGlyph $g $n $pal.indigo $pal.violet }

# 11. mime (Mime Tools root): Dedicated bidirectional encode/decode arrows '⇄'
$menuIcons['mime'] = {
    param($g, $n, $pal)
    $u = ($n * $script:SS) / 24.0
    $sw = if ($n -eq 16) { 2.0 * $u } else { 1.75 * $u }

    # Top arrow pointing right (Encode ->)
    $pR = New-PenR (ColorHex $pal.cyan) $sw
    $g.DrawLine($pR, 3.6*$u, 8.2*$u, 19.8*$u, 8.2*$u)
    $g.DrawLine($pR, 16.0*$u, 4.6*$u, 20.0*$u, 8.2*$u)
    $g.DrawLine($pR, 16.0*$u, 11.8*$u, 20.0*$u, 8.2*$u)
    $pR.Dispose()

    # Bottom arrow pointing left (<- Decode)
    $pL = New-PenR (ColorHex $pal.green) $sw
    $g.DrawLine($pL, 20.4*$u, 15.8*$u, 4.2*$u, 15.8*$u)
    $g.DrawLine($pL, 8.0*$u, 12.2*$u, 4.0*$u, 15.8*$u)
    $g.DrawLine($pL, 8.0*$u, 19.4*$u, 4.0*$u, 15.8*$u)
    $pL.Dispose()
}

# 12-13. Base64 Encode / Decode
$menuIcons['b64_enc'] = { param($g, $n, $pal) Draw-DuotoneBadgeLabel $g $n '64' $pal.cyan 'enc' $pal }
$menuIcons['b64_dec'] = { param($g, $n, $pal) Draw-DuotoneBadgeLabel $g $n '64' $pal.cyan 'dec' $pal }

# 14-15. URL Encode / Decode (interlocked diagonal link chain + direction badge)
function Draw-UrlLink($g, [int]$n, [string]$dir, $pal) {
    $u = ($n * $script:SS) / 24.0
    $state = $g.Save()
    $g.TranslateTransform(10.6*$u, 10.6*$u)
    $g.RotateTransform(-45)
    $sw = if ($n -eq 16) { 1.85 * $u } else { 1.65 * $u }

    $p1 = New-RoundedRectPath (1.2*$u) (-3.4*$u) (8.2*$u) (6.8*$u) (3.3*$u)
    $pen1 = New-PenR (ColorHex $pal.teal) $sw
    $g.DrawPath($pen1, $p1); $pen1.Dispose(); $p1.Dispose()

    $p2 = New-RoundedRectPath (-9.4*$u) (-3.4*$u) (8.2*$u) (6.8*$u) (3.3*$u)
    $pen2 = New-PenR (ColorHex $pal.cyan) $sw
    $g.DrawPath($pen2, $p2); $pen2.Dispose(); $p2.Dispose()

    $penM = New-PenR (ColorHex $pal.teal) ($sw * 0.9)
    $g.DrawLine($penM, -3.5*$u, 0, 3.5*$u, 0)
    $penM.Dispose()
    $g.Restore($state)

    Draw-DirectionBadge $g $n $dir $pal
}
$menuIcons['url_enc'] = { param($g, $n, $pal) Draw-UrlLink $g $n 'enc' $pal }
$menuIcons['url_dec'] = { param($g, $n, $pal) Draw-UrlLink $g $n 'dec' $pal }

# 16-17. Hex Encode / Decode
$menuIcons['hex_enc'] = { param($g, $n, $pal) Draw-DuotoneBadgeLabel $g $n '0x' $pal.magenta 'enc' $pal }
$menuIcons['hex_dec'] = { param($g, $n, $pal) Draw-DuotoneBadgeLabel $g $n '0x' $pal.magenta 'dec' $pal }

# 18-19. HTML Encode / Decode ('</>' + direction badge)
function Draw-HtmlTag($g, [int]$n, [string]$dir, $pal) {
    $u = ($n * $script:SS) / 24.0
    $sw = if ($n -eq 16) { 1.95 * $u } else { 1.75 * $u }

    $penB = New-PenR (ColorHex $pal.orange) $sw
    $g.DrawLine($penB, 7.0*$u, 6.4*$u,  2.6*$u, 11.2*$u)
    $g.DrawLine($penB, 2.6*$u, 11.2*$u, 7.0*$u, 16.0*$u)
    $g.DrawLine($penB, 14.6*$u, 6.4*$u,  19.0*$u, 11.2*$u)
    $g.DrawLine($penB, 19.0*$u, 11.2*$u, 14.6*$u, 16.0*$u)
    $penB.Dispose()

    $penS = New-PenR (ColorHex $pal.amber) ($sw * 0.92)
    $g.DrawLine($penS, 12.6*$u, 4.4*$u, 9.0*$u, 18.0*$u)
    $penS.Dispose()

    Draw-DirectionBadge $g $n $dir $pal
}
$menuIcons['html_enc'] = { param($g, $n, $pal) Draw-HtmlTag $g $n 'enc' $pal }
$menuIcons['html_dec'] = { param($g, $n, $pal) Draw-HtmlTag $g $n 'dec' $pal }

# 20-21. QP Encode / Decode
$menuIcons['qp_enc'] = { param($g, $n, $pal) Draw-DuotoneBadgeLabel $g $n 'QP' $pal.amber 'enc' $pal }
$menuIcons['qp_dec'] = { param($g, $n, $pal) Draw-DuotoneBadgeLabel $g $n 'QP' $pal.amber 'dec' $pal }

# 22. saml_dec (SAML Decode): Fluent Duotone hollow security shield + 'S' + Decode arrow
$menuIcons['saml_dec'] = {
    param($g, $n, $pal)
    $u = ($n * $script:SS) / 24.0
    $shield = New-Object System.Drawing.Drawing2D.GraphicsPath
    $shield.AddLine(10.8*$u, 2.4*$u, 18.8*$u, 5.2*$u)
    $shield.AddBezier(18.8*$u, 5.2*$u, 18.8*$u, 12.2*$u, 16.5*$u, 17.5*$u, 10.8*$u, 21.0*$u)
    $shield.AddBezier(10.8*$u, 21.0*$u, 5.1*$u, 17.5*$u, 2.8*$u, 12.2*$u, 2.8*$u, 5.2*$u)
    $shield.CloseFigure()

    $fb = New-Object System.Drawing.SolidBrush((ColorHex $pal.teal $pal.tintA))
    $g.FillPath($fb, $shield); $fb.Dispose()

    $sw = if ($n -eq 16) { 1.75 * $u } else { 1.55 * $u }
    $pen = New-PenR (ColorHex $pal.teal) $sw
    $g.DrawPath($pen, $shield); $pen.Dispose(); $shield.Dispose()

    $fontPt = if ($n -eq 16) { 11.2 * $u } else { 10.5 * $u }
    $font = New-Object System.Drawing.Font('Segoe UI', $fontPt, [System.Drawing.FontStyle]::Bold, [System.Drawing.GraphicsUnit]::Pixel)
    $sf = New-Object System.Drawing.StringFormat
    $sf.Alignment = [System.Drawing.StringAlignment]::Center
    $sf.LineAlignment = [System.Drawing.StringAlignment]::Center
    $tx = New-Object System.Drawing.SolidBrush((ColorHex $pal.teal))
    $g.DrawString('S', $font, $tx, [System.Drawing.RectangleF]::new(2.8*$u, 4.4*$u, 16.0*$u, 14.0*$u), $sf)
    $tx.Dispose(); $sf.Dispose(); $font.Dispose()

    Draw-DirectionBadge $g $n 'dec' $pal
}

# 23. options (Options...): Crisp 8-tooth Fluent Duotone gear
$menuIcons['options'] = {
    param($g, $n, $pal)
    $hi = $n * $script:SS
    $u = $hi / 24.0
    $cx = 12.0 * $u; $cy = 12.0 * $u
    $teeth = 8
    $rOuter = 9.8 * $u; $rInner = 7.3 * $u
    $step = (2 * [math]::PI) / $teeth
    $pts = New-Object System.Collections.Generic.List[System.Drawing.PointF]
    for ($i = 0; $i -lt $teeth; $i++) {
        $a = $i * $step - [math]::PI / 2
        $angles = @(
            @(($a - $step * 0.27), $rInner),
            @(($a - $step * 0.15), $rOuter),
            @(($a + $step * 0.15), $rOuter),
            @(($a + $step * 0.27), $rInner)
        )
        foreach ($pair in $angles) {
            $ang = $pair[0]; $rad = $pair[1]
            $pts.Add([System.Drawing.PointF]::new($cx + [math]::Cos($ang) * $rad, $cy + [math]::Sin($ang) * $rad))
        }
    }
    $gp = New-Object System.Drawing.Drawing2D.GraphicsPath
    $gp.AddPolygon($pts.ToArray())
    $holeR = 3.6 * $u
    $gp.AddEllipse($cx - $holeR, $cy - $holeR, $holeR * 2, $holeR * 2)
    $gp.FillMode = [System.Drawing.Drawing2D.FillMode]::Alternate

    $fb = New-Object System.Drawing.SolidBrush((ColorHex $pal.slate $pal.tintA))
    $g.FillPath($fb, $gp); $fb.Dispose()

    $sw = if ($n -eq 16) { 1.45 * $u } else { 1.25 * $u }
    $pen = New-PenR (ColorHex $pal.slate) $sw
    $g.DrawPath($pen, $gp); $pen.Dispose()
    $gp.Dispose()
}

# ------------------------------------------------------------------------------
# Generate 6 toolbar BMPs
# ------------------------------------------------------------------------------
$toolbarPreviews = [ordered]@{}
foreach ($sz in @(16, 24)) {
    foreach ($st in @('default', 'hot', 'bw')) {
        $canvas = New-HiCanvas $sz
        Draw-ToolbarBadge $canvas.G $sz $st
        $canvas.G.Dispose()
        $bgra = Downsample-StraightAlpha $canvas.Bmp $sz
        $canvas.Bmp.Dispose()

        $fname = "toolbar_${sz}_${st}.bmp"
        $outPath = Join-Path $iconRoot $fname
        Write-Bmp32StraightAlpha $outPath $sz $bgra
        $toolbarPreviews[$fname] = @{ Size = $sz; Data = $bgra }
        Write-Output "BMP: $fname ($((Get-Item -LiteralPath $outPath).Length) bytes)"
    }
}

# ------------------------------------------------------------------------------
# Generate 46 multi-frame menu ICOs (23 light + 23 dark, each with 16/24/32px)
# ------------------------------------------------------------------------------
$menuPreviews = @{ light = [ordered]@{}; dark = [ordered]@{} }
foreach ($themeName in @('light', 'dark')) {
    $pal = $palettes[$themeName]
    $outDir = if ($themeName -eq 'light') { $lightDir } else { $darkDir }
    foreach ($name in $menuIcons.Keys) {
        $frames = @{}
        foreach ($sz in @(16, 24, 32)) {
            $canvas = New-HiCanvas $sz
            & $menuIcons[$name] $canvas.G $sz $pal
            $canvas.G.Dispose()
            $frames[$sz] = Downsample-StraightAlpha $canvas.Bmp $sz
            $canvas.Bmp.Dispose()
        }
        $outPath = Join-Path $outDir "${name}.ico"
        Write-MultiFrameIco $outPath $frames
        $menuPreviews[$themeName][$name] = $frames
    }
    Write-Output "ICO ($themeName): generated $($menuIcons.Keys.Count) multi-frame files (16/24/32px)"
}

# ------------------------------------------------------------------------------
# Optional Visual QA contact sheets (Light & Dark + real hover bar simulation)
# ------------------------------------------------------------------------------
if ($PreviewDir) {
    New-Item -ItemType Directory -Force -Path $PreviewDir | Out-Null

    function Draw-Composited($bmp, [int]$ox, [int]$oy, [int]$n, [int]$scale, [byte[]]$bgra, [System.Drawing.Color]$bg) {
        for ($y = 0; $y -lt $n; $y++) {
            for ($x = 0; $x -lt $n; $x++) {
                $idx = ($y * $n + $x) * 4
                $sb = $bgra[$idx]; $sg = $bgra[$idx + 1]; $sr = $bgra[$idx + 2]
                $sa = $bgra[$idx + 3] / 255.0
                $r = [int][math]::Min(255, [math]::Max(0, [math]::Round($sr * $sa + $bg.R * (1.0 - $sa))))
                $gr = [int][math]::Min(255, [math]::Max(0, [math]::Round($sg * $sa + $bg.G * (1.0 - $sa))))
                $b = [int][math]::Min(255, [math]::Max(0, [math]::Round($sb * $sa + $bg.B * (1.0 - $sa))))
                $c = [System.Drawing.Color]::FromArgb(255, $r, $gr, $b)
                for ($dy = 0; $dy -lt $scale; $dy++) {
                    for ($dx = 0; $dx -lt $scale; $dx++) {
                        $bmp.SetPixel($ox + $x * $scale + $dx, $oy + $y * $scale + $dy, $c)
                    }
                }
            }
        }
    }

    $configs = @(
        @{ Theme = 'light'; File = 'plan_c_preview_light.png'; Bg = (ColorHex '#F2F2F2'); Hover = (ColorHex '#91C9F7'); Text = (ColorHex '#0F172A'); Title = 'Plan C — Light Theme (#F2F2F2 bg, #91C9F7 Windows menu hover) — 24px 3x + 24px 1x + 16px 1x' },
        @{ Theme = 'dark';  File = 'plan_c_preview_dark.png';  Bg = (ColorHex '#202020'); Hover = (ColorHex '#3D3D3D'); Text = (ColorHex '#E2E8F0'); Title = 'Plan C — Very Dark Theme (#202020 bg, #3D3D3D hover) — 24px 3x + 24px 1x + 16px 1x' }
    )

    foreach ($cfg in $configs) {
        $cols = 6
        $names = @($menuPreviews[$cfg.Theme].Keys)
        $rows = [math]::Ceiling($names.Count / $cols)
        $cellW = 186; $cellH = 114
        $tbBand = 128
        $W = $cols * $cellW + 24
        $H = 34 + $tbBand + $rows * $cellH + 20

        $prev = New-Object System.Drawing.Bitmap($W, $H)
        $pg = [System.Drawing.Graphics]::FromImage($prev)
        $pg.Clear($cfg.Bg)
        $tFont = New-Object System.Drawing.Font('Segoe UI', 11, [System.Drawing.FontStyle]::Bold)
        $lFont = New-Object System.Drawing.Font('Segoe UI', 8.5)
        $txBrush = New-Object System.Drawing.SolidBrush($cfg.Text)
        $hoverBrush = New-Object System.Drawing.SolidBrush($cfg.Hover)

        $pg.DrawString($cfg.Title, $tFont, $txBrush, 14, 10)

        # Toolbar 6-state row
        $pg.DrawString('EmEditor Toolbar 6 States (16px & 24px, 1x + 3x):', $lFont, $txBrush, 14, 38)
        $tx = 14
        foreach ($tbName in $toolbarPreviews.Keys) {
            $tb = $toolbarPreviews[$tbName]
            Draw-Composited $prev $tx 58 $tb.Size 2 $tb.Data $cfg.Bg
            Draw-Composited $prev ($tx + $tb.Size * 2 + 8) (58 + [int]((48 - $tb.Size) / 2)) $tb.Size 1 $tb.Data $cfg.Bg
            $pg.DrawString($tbName.Replace('toolbar_','').Replace('.bmp',''), $lFont, $txBrush, $tx, 114)
            $tx += 172
        }

        # Separator line
        $sepPen = New-Object System.Drawing.Pen((ColorHex '#888888' 80), 1)
        $pg.DrawLine($sepPen, 12, 144, $W - 12, 144)
        $sepPen.Dispose()

        # 23 Menu icons grid (bottom half of alternating rows show hover strip!)
        for ($i = 0; $i -lt $names.Count; $i++) {
            $nm = $names[$i]
            $r = [math]::Floor($i / $cols); $c = $i % $cols
            $cx = 14 + $c * $cellW
            $cy = 158 + $r * $cellH

            # Normal background left, hover background right for the 1x previews
            $pg.FillRectangle($hoverBrush, $cx + 88, $cy + 36, 82, 34)

            $frames = $menuPreviews[$cfg.Theme][$nm]
            Draw-Composited $prev $cx $cy 24 3 $frames[24] $cfg.Bg           # 72x72 zoomed 24px frame
            Draw-Composited $prev ($cx + 96) ($cy + 41) 24 1 $frames[24] $cfg.Hover # 24px 1x on hover!
            Draw-Composited $prev ($cx + 132) ($cy + 45) 16 1 $frames[16] $cfg.Hover # 16px 1x on hover!
            Draw-Composited $prev ($cx + 96) ($cy + 6) 24 1 $frames[24] $cfg.Bg     # 24px 1x on normal!
            Draw-Composited $prev ($cx + 132) ($cy + 10) 16 1 $frames[16] $cfg.Bg   # 16px 1x on normal!

            $pg.DrawString($nm, $lFont, $txBrush, $cx, $cy + 80)
        }

        $tFont.Dispose(); $lFont.Dispose(); $txBrush.Dispose(); $hoverBrush.Dispose(); $pg.Dispose()
        $outPng = Join-Path $PreviewDir $cfg.File
        $prev.Save($outPng, [System.Drawing.Imaging.ImageFormat]::Png)
        $prev.Dispose()
        Write-Output "PREVIEW: $outPng"
    }
}
