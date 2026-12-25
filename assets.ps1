param([Parameter(Mandatory)][string]$Destination)

Add-Type -AssemblyName System.Drawing

function Color($hex) { [Drawing.ColorTranslator]::FromHtml($hex) }
function Rect($x, $y, $w, $h) { [Drawing.RectangleF]::new($x, $y, $w, $h) }
function Round-Rect($x, $y, $w, $h, $radius) {
    $path = [Drawing.Drawing2D.GraphicsPath]::new()
    $d = $radius * 2
    $path.AddArc($x, $y, $d, $d, 180, 90)
    $path.AddArc(($x+$w-$d), $y, $d, $d, 270, 90)
    $path.AddArc(($x+$w-$d), ($y+$h-$d), $d, $d, 0, 90)
    $path.AddArc($x, ($y+$h-$d), $d, $d, 90, 90)
    $path.CloseFigure()
    return $path
}
function Fill-Round($g, $hex, $x, $y, $w, $h, $r) {
    $brush = [Drawing.SolidBrush]::new((Color $hex))
    $path = Round-Rect $x $y $w $h $r
    try { $g.FillPath($brush, $path) } finally { $brush.Dispose(); $path.Dispose() }
}
function Text($g, $value, $x, $y, $px, $hex, [switch]$Bold) {
    $style = if ($Bold) { [Drawing.FontStyle]::Bold } else { [Drawing.FontStyle]::Regular }
    $font = [Drawing.Font]::new('Segoe UI', $px, $style, [Drawing.GraphicsUnit]::Pixel)
    $brush = [Drawing.SolidBrush]::new((Color $hex))
    try { $g.DrawString($value, $font, $brush, $x, $y) } finally { $brush.Dispose(); $font.Dispose() }
}
function Render($name, $width, $height, [scriptblock]$draw) {
    $image = [Drawing.Bitmap]::new($width, $height, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($image)
    try {
        $g.SmoothingMode = [Drawing.Drawing2D.SmoothingMode]::AntiAlias
        $g.TextRenderingHint = [Drawing.Text.TextRenderingHint]::AntiAliasGridFit
        & $draw $g
        $image.Save((Join-Path $Destination $name), [Drawing.Imaging.ImageFormat]::Png)
    } finally { $g.Dispose(); $image.Dispose() }
}

foreach ($logo in @(@('Store.png', 50), @('Logo44.png', 44), @('Logo150.png', 150))) {
    Render $logo[0] $logo[1] $logo[1] {
        param($g)
        $g.ScaleTransform($logo[1] / 44.0, $logo[1] / 44.0)
        Fill-Round $g '#20233A' 1 1 42 42 11
        Fill-Round $g '#A5A8FF' 10 25 6 8 2
        Fill-Round $g '#80C8FF' 19 18 6 15 2
        Fill-Round $g '#6CE8B1' 28 11 6 22 2
    }
}

foreach ($dark in @($true, $false)) {
    $name = if ($dark) { 'PreviewDark.png' } else { 'PreviewLight.png' }
    Render $name 300 304 {
        param($g)
        $bg, $fg, $muted, $accent, $track, $button = if ($dark) {
            '#202127', '#F5F5FA', '#B0B3BF', '#AAB4FF', '#4A4C56', '#383B46'
        } else {
            '#F7F7FC', '#222330', '#55596D', '#354CB3', '#CDD1D9', '#E4E6F1'
        }
        Fill-Round $g $bg 0 0 300 304 16
        Fill-Round $g $accent 20 21 5 14 2
        Text $g 'Copilot Quota' 32 17 14 $fg -Bold
        Text $g 'Included credits' 18 48 15 $fg -Bold
        Text $g '420.25' 18 68 24 $fg -Bold
        Text $g '/ 1,500 AI credits' 108 81 12 $muted
        Fill-Round $g $track 20 108 260 4 2
        Fill-Round $g $accent 20 108 73 4 2
        Text $g 'Resets Jan 01 UTC' 18 118 12 $muted
        Text $g 'Additional usage' 18 150 15 $fg -Bold
        Text $g 'Enabled' 232 152 12 $muted
        Text $g '$0' 18 170 24 $fg -Bold
        Text $g '/ $10 budget' 50 183 12 $muted
        Fill-Round $g $track 20 210 260 4 2
        Text $g 'Updated 09:41:08 / Refresh' 78 255 12 $muted
        Text $g 'GitHub token usage' 97 275 12 $accent
        Fill-Round $g $accent 99 290 102 1 0.5
    }
}
