# SPDX-License-Identifier: GPL-3.0-or-later
# Draws the mouse button icons (white on transparent, 50x50) for the keyboard / mouse button
# pictures, from scratch: a squarish mouse body, one straight line between the two buttons, one
# across under them, the wheel as a small pill; the pressed part filled. Drawn 4x larger and
# reduced, for smooth edges. Also writes a preview of all of them on a dark background.
#
#   .\tools\draw_mouse_icons.ps1 -Out assets\button-icons\mouse
param([string]$Out = 'assets\button-icons\mouse')
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent $PSScriptRoot
$dir = if ([IO.Path]::IsPathRooted($Out)) { $Out } else { Join-Path $root $Out }
New-Item -ItemType Directory -Force $dir | Out-Null

$S = 4                       # drawing scale
$size = 50
$white = [Drawing.Color]::White

function RoundRect([float]$x, [float]$y, [float]$w, [float]$h, [float]$r) {
    $p = New-Object Drawing.Drawing2D.GraphicsPath
    $d = 2 * $r
    $p.AddArc($x, $y, $d, $d, 180, 90)
    $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90)
    $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $p.CloseFigure()
    return $p
}

function Arrow($g, [float]$cx, [float]$cy, [string]$dir, [float]$len) {
    # a small solid arrow pointing $dir, its tip $len from the centre
    $a = $len; $b = $len * 0.55
    # (parentheses: in PowerShell the comma binds tighter than + and -)
    $pts = switch ($dir) {
        'up'    { @(@($cx, ($cy - $a)), @(($cx - $b), $cy), @(($cx + $b), $cy)) }
        'down'  { @(@($cx, ($cy + $a)), @(($cx - $b), $cy), @(($cx + $b), $cy)) }
        'left'  { @(@(($cx - $a), $cy), @($cx, ($cy - $b)), @($cx, ($cy + $b))) }
        'right' { @(@(($cx + $a), $cy), @($cx, ($cy - $b)), @($cx, ($cy + $b))) }
    }
    $pf = $pts | ForEach-Object { New-Object Drawing.PointF ([float]$_[0] * $S), ([float]$_[1] * $S) }
    $g.FillPolygon((New-Object Drawing.SolidBrush $white), [Drawing.PointF[]]$pf)
}

# One icon. $body: x, y, w, h of the mouse (in 50x50 units); $fill: left, right, wheel or none;
# $extra: a script block drawing more (arrows, side buttons) with $g.
function Draw([string]$name, [float[]]$body, [string]$fill, [scriptblock]$extra) {
    $big = New-Object Drawing.Bitmap ($size * $S), ($size * $S)
    $g = [Drawing.Graphics]::FromImage($big)
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear([Drawing.Color]::Transparent)
    $stroke = 3.0 * $S
    $pen = New-Object Drawing.Pen $white, $stroke
    $pen.LineJoin = 'Round'
    $brush = New-Object Drawing.SolidBrush $white
    $x = $body[0] * $S; $y = $body[1] * $S; $w = $body[2] * $S; $h = $body[3] * $S
    $r = 6.0 * $S
    $split = $y + $h * 0.42                     # the line under the buttons
    $mid = $x + $w / 2                          # the line between them
    $ww = 5.0 * $S; $wh = 9.0 * $S              # the wheel
    $wx = $mid - $ww / 2; $wy = $y + ($split - $y - $wh) / 2
    $outline = RoundRect $x $y $w $h $r
    $wheel = RoundRect $wx $wy $ww $wh ($ww / 2)
    $gap = 2.5 * $S                             # space kept clear around the wheel
    $wheel_clear = RoundRect ($wx - $gap) ($wy - $gap) ($ww + 2 * $gap) ($wh + 2 * $gap) ($ww / 2 + $gap)

    # The pressed button: the body's shape inside that button's box, minus the space around the wheel.
    if ($fill -eq 'left' -or $fill -eq 'right') {
        $box = if ($fill -eq 'left') { New-Object Drawing.RectangleF $x, $y, ($mid - $x), ($split - $y) }
               else { New-Object Drawing.RectangleF $mid, $y, ($x + $w - $mid), ($split - $y) }
        $region = New-Object Drawing.Region $outline
        $region.Intersect($box)
        $region.Exclude($wheel_clear)
        $g.FillRegion($brush, $region)
    }
    $g.DrawPath($pen, $outline)
    $g.DrawLine($pen, $x, $split, $x + $w, $split)
    # the line between the buttons, broken around the wheel
    $g.DrawLine($pen, $mid, $y, $mid, $wy - $gap + $stroke / 2)
    $g.DrawLine($pen, $mid, $wy + $wh + $gap - $stroke / 2, $mid, $split)
    $wheel_pen = New-Object Drawing.Pen $white, (2.2 * $S)
    if ($fill -eq 'wheel') { $g.FillPath($brush, $wheel) }
    $g.DrawPath($wheel_pen, $wheel)
    if ($extra) { & $extra $g }

    $small = New-Object Drawing.Bitmap $size, $size
    $gs = [Drawing.Graphics]::FromImage($small)
    $gs.InterpolationMode = 'HighQualityBicubic'
    $gs.PixelOffsetMode = 'HighQuality'
    $gs.Clear([Drawing.Color]::Transparent)
    $gs.DrawImage($big, 0, 0, $size, $size)
    $small.Save((Join-Path $dir "$name.png"), [Drawing.Imaging.ImageFormat]::Png)
    # the same icon at 4x (200x200), for a button sheet sent to the card at four times its size
    $big.Save((Join-Path $dir "$name@4x.png"), [Drawing.Imaging.ImageFormat]::Png)
    $gs.Dispose(); $g.Dispose(); $big.Dispose(); $small.Dispose()
}

$full = [float[]](12.5, 4, 25, 42)     # the mouse alone
$side = [float[]](15.5, 4, 22, 38)     # leaving room for something beside or under it
$small_body = [float[]](15.5, 9, 19, 32) # mouse_move: room for arrows on all sides

Draw 'mouse_left' $full 'left' $null
Draw 'mouse_right' $full 'right' $null
Draw 'mouse_middle' $full 'wheel' $null
Draw 'mouse_wheel_up' ([float[]](12.5, 10, 25, 37)) 'wheel' { param($g) Arrow $g 25 5 'up' 5.5 }
Draw 'mouse_wheel_down' ([float[]](12.5, 3, 25, 37)) 'wheel' { param($g) Arrow $g 25 45 'down' 5.5 }
Draw 'mouse_4' $side 'none' { param($g) $g.FillRectangle((New-Object Drawing.SolidBrush $white), 11 * $S, 21 * $S, 4.5 * $S, 6 * $S) }
Draw 'mouse_5' $side 'none' { param($g) $g.FillRectangle((New-Object Drawing.SolidBrush $white), 11 * $S, 30 * $S, 4.5 * $S, 6 * $S) }
Draw 'mouse_move' $small_body 'none' {
    param($g)
    Arrow $g 25 5 'up' 5.5; Arrow $g 25 45 'down' 5.5; Arrow $g 7 25 'left' 5.5; Arrow $g 43 25 'right' 5.5
}

# Preview: every icon at 3x (from the 4x pictures) on a dark and on a bright background.
$names = 'mouse_left', 'mouse_right', 'mouse_middle', 'mouse_wheel_up', 'mouse_wheel_down', 'mouse_4', 'mouse_5', 'mouse_move'
$k = 3; $cell = 60 * $k
$prev = New-Object Drawing.Bitmap ($cell * $names.Count), ($cell * 2)
$g = [Drawing.Graphics]::FromImage($prev)
$g.InterpolationMode = 'HighQualityBicubic'
$g.FillRectangle((New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(20, 20, 22))), 0, 0, $prev.Width, $cell)
$g.FillRectangle((New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(150, 150, 150))), 0, $cell, $prev.Width, $cell)
for ($i = 0; $i -lt $names.Count; $i++) {
    $img = [Drawing.Image]::FromFile((Join-Path $dir "$($names[$i])@4x.png"))
    $g.DrawImage($img, $i * $cell + 5 * $k, 5 * $k, 50 * $k, 50 * $k)
    $g.DrawImage($img, $i * $cell + 5 * $k, $cell + 5 * $k, 50 * $k, 50 * $k)
    $img.Dispose()
}
$prev.Save((Join-Path $dir 'preview.png'), [Drawing.Imaging.ImageFormat]::Png)
"icons and preview in $dir"
