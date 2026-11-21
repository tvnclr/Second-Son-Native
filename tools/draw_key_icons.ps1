# SPDX-License-Identifier: GPL-3.0-or-later
# Draws the keyboard key icons (white on transparent) for the keyboard / mouse button pictures,
# from scratch: a rounded-square keycap outline with the key's name inside in a bold condensed
# letter (Bahnschrift, Windows' own), arrows as shapes, WASD and the arrow keys as four small caps.
# 50x50 (58x50 for wide keys) and the same at 4x (name@4x.png). The mouse icons come from
# draw_mouse_icons.ps1 in the same style. Writes a preview of some of them.
#
#   .\tools\draw_key_icons.ps1 -Out assets\button-icons\keys
param([string]$Out = 'assets\button-icons\keys')
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent $PSScriptRoot
$dir = if ([IO.Path]::IsPathRooted($Out)) { $Out } else { Join-Path $root $Out }
New-Item -ItemType Directory -Force $dir | Out-Null

$S = 4
$white = [Drawing.Color]::White
$family = New-Object Drawing.FontFamily 'Bahnschrift SemiBold Condensed'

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

# A keycap: outline in the box (x, y, w, h, in 1x units), stroke and radius in 1x units.
function Cap($g, [float]$x, [float]$y, [float]$w, [float]$h, [float]$stroke, [float]$radius) {
    $pen = New-Object Drawing.Pen $white, ($stroke * $S)
    $pen.LineJoin = 'Round'
    $h2 = $stroke / 2
    $g.DrawPath($pen, (RoundRect (($x + $h2) * $S) (($y + $h2) * $S) (($w - $stroke) * $S) (($h - $stroke) * $S) ($radius * $S)))
}

# The label as filled outlines, as large as fits the box (1x units), centred, never wider than tall
# allows; `most` caps the height (single letters are big, long names smaller).
function Label($g, [string]$text, [float]$x, [float]$y, [float]$w, [float]$h, [float]$most) {
    $path = New-Object Drawing.Drawing2D.GraphicsPath ([Drawing.Drawing2D.FillMode]::Winding) # the font's outlines overlap
    $path.AddString($text, $family, [int][Drawing.FontStyle]::Bold, 100, (New-Object Drawing.PointF 0, 0), [Drawing.StringFormat]::GenericTypographic)
    $b = $path.GetBounds()
    $scale = [Math]::Min(($w * $S) / $b.Width, ([Math]::Min($h, $most) * $S) / $b.Height)
    $m = New-Object Drawing.Drawing2D.Matrix
    $m.Translate(($x + $w / 2) * $S, ($y + $h / 2) * $S)
    $m.Scale($scale, $scale)
    $m.Translate(-($b.X + $b.Width / 2), -($b.Y + $b.Height / 2))
    $path.Transform($m)
    $g.FillPath((New-Object Drawing.SolidBrush $white), $path)
}

# A solid arrow (1x units): its tip `len` from (cx, cy) towards `dir`, with a short stem.
function Arrow($g, [float]$cx, [float]$cy, [string]$dir, [float]$len) {
    $head = $len * 0.55; $half = $len * 0.6; $stem = $len * 0.22
    # points for an arrow pointing up, centred on (0, 0)
    $pts = @(@(0, (-$len)), @($half, (-$len + $head)), @($stem, (-$len + $head)), @($stem, $len),
             @((-$stem), $len), @((-$stem), (-$len + $head)), @((-$half), (-$len + $head)))
    $angle = switch ($dir) { 'up' { 0 } 'right' { 90 } 'down' { 180 } 'left' { 270 } }
    $rad = $angle * [Math]::PI / 180
    $pf = foreach ($p in $pts) {
        $px = $p[0] * [Math]::Cos($rad) - $p[1] * [Math]::Sin($rad)
        $py = $p[0] * [Math]::Sin($rad) + $p[1] * [Math]::Cos($rad)
        New-Object Drawing.PointF (($cx + $px) * $S), (($cy + $py) * $S)
    }
    $g.FillPolygon((New-Object Drawing.SolidBrush $white), [Drawing.PointF[]]$pf)
}

function Save([string]$name, [int]$w, [int]$h, [scriptblock]$draw) {
    $big = New-Object Drawing.Bitmap ($w * $S), ($h * $S)
    $g = [Drawing.Graphics]::FromImage($big)
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear([Drawing.Color]::Transparent)
    & $draw $g
    $big.Save((Join-Path $dir "$name@4x.png"), [Drawing.Imaging.ImageFormat]::Png)
    $small = New-Object Drawing.Bitmap $w, $h
    $gs = [Drawing.Graphics]::FromImage($small)
    $gs.InterpolationMode = 'HighQualityBicubic'
    $gs.PixelOffsetMode = 'HighQuality'
    $gs.Clear([Drawing.Color]::Transparent)
    $gs.DrawImage($big, 0, 0, $w, $h)
    $small.Save((Join-Path $dir "$name.png"), [Drawing.Imaging.ImageFormat]::Png)
    $gs.Dispose(); $g.Dispose(); $big.Dispose(); $small.Dispose()
}

# A key with a text label: 50x50 for one or two letters, 58x50 for longer names.
function Key([string]$name, [string]$label) {
    $w = if ($label.Length -le 2) { 50 } else { 58 }
    $most = if ($label.Length -le 1) { 26 } elseif ($label.Length -le 2) { 22 } else { 16 }
    Save $name $w 50 {
        param($g)
        Cap $g 3 3 ($w - 6) 44 3 8
        Label $g $label 10.5 9 ($w - 21) 32 $most
    }
}

function ArrowKey([string]$name, [string]$direction) {
    Save $name 50 50 { param($g) Cap $g 3 3 44 44 3 8; Arrow $g 25 25 $direction 11 }
}

# Four small caps in a plus: W A S D, or the four arrows.
function Cluster([string]$name, [string[]]$labels) {
    Save $name 50 50 {
        param($g)
        $c = 15; $gap = 1
        $spots = @(@(17.5, 9), @(1.5, 26), @(17.5, 26), @(33.5, 26))
        $dirs = 'up', 'left', 'down', 'right'
        for ($i = 0; $i -lt 4; $i++) {
            $sx = $spots[$i][0]; $sy = $spots[$i][1]
            Cap $g $sx $sy $c $c 1.8 3.5
            if ($labels[$i] -eq '<arrow>') { Arrow $g ($sx + $c / 2) ($sy + $c / 2) $dirs[$i] 4.2 }
            else { Label $g $labels[$i] ($sx + 3) ($sy + 3) ($c - 6) ($c - 6) 9 }
        }
    }
}

$keys = [ordered]@{}
foreach ($c in [char[]]'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789') { $keys["key_$c"] = "$c" }
1..12 | ForEach-Object { $keys["key_F$_"] = "F$_" }
$keys += [ordered]@{
    key_Space = 'SPACE'; key_Enter = 'ENTER'; key_Esc = 'ESC'; key_Tab = 'TAB'; key_Backspace = 'BACK'
    key_Caps = 'CAPS'; key_LShift = 'SHIFT'; key_RShift = 'R SHIFT'; key_LCtrl = 'CTRL'; key_RCtrl = 'R CTRL'
    key_LAlt = 'ALT'; key_RAlt = 'R ALT'; key_Insert = 'INS'; key_Delete = 'DEL'; key_Home = 'HOME'
    key_End = 'END'; key_PageUp = 'PG UP'; key_PageDown = 'PG DN'
    key_NumPlus = 'NUM +'; key_NumMinus = 'NUM -'; key_NumEnter = 'NUM ENT'
    key_Minus = '-'; key_Equals = '='; key_Comma = ','; key_Period = '.'; key_Slash = '/'; key_Semicolon = ';'
    key_Quote = "'"; key_LBracket = '['; key_RBracket = ']'; key_Backslash = '\'; key_Grave = '`'
}
0..9 | ForEach-Object { $keys["key_Num$_"] = "NUM $_" }
foreach ($k in $keys.Keys) { Key $k $keys[$k] }
ArrowKey 'key_Up' 'up'; ArrowKey 'key_Down' 'down'; ArrowKey 'key_Left' 'left'; ArrowKey 'key_Right' 'right'
Cluster 'move_WASD' @('W', 'A', 'S', 'D')
Cluster 'move_Arrows' @('<arrow>', '<arrow>', '<arrow>', '<arrow>')

# Preview: a few of them at 3x (from the 4x pictures) on a dark and on a bright background.
$names = 'key_Q', 'key_E', 'key_Space', 'key_LShift', 'key_Enter', 'key_F5', 'key_Up', 'move_WASD', 'move_Arrows', 'key_Num7', 'key_PageUp'
$k = 3; $cell = 64 * $k
$prev = New-Object Drawing.Bitmap ($cell * $names.Count), ($cell * 2)
$g = [Drawing.Graphics]::FromImage($prev)
$g.InterpolationMode = 'HighQualityBicubic'
$g.FillRectangle((New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(20, 20, 22))), 0, 0, $prev.Width, $cell)
$g.FillRectangle((New-Object Drawing.SolidBrush ([Drawing.Color]::FromArgb(150, 150, 150))), 0, $cell, $prev.Width, $cell)
for ($i = 0; $i -lt $names.Count; $i++) {
    $img = [Drawing.Image]::FromFile((Join-Path $dir "$($names[$i])@4x.png"))
    $w = $img.Width / $S * $k; $h = $img.Height / $S * $k
    $g.DrawImage($img, $i * $cell + 3 * $k, 7 * $k, $w, $h)
    $g.DrawImage($img, $i * $cell + 3 * $k, $cell + 7 * $k, $w, $h)
    $img.Dispose()
}
$prev.Save((Join-Path $dir 'preview.png'), [Drawing.Imaging.ImageFormat]::Png)
"$((Get-ChildItem $dir -Filter *@4x.png).Count) icons and a preview in $dir"
