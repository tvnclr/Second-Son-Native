# SPDX-License-Identifier: GPL-3.0-or-later
# White sprayed glyphs for the game's coloured prompt pictures (prompt_pictures, stage 6 of the
# interface job, 26/11/2026): the red and orange R2 / L2 blocks, the blue triangle and the red
# square in their circles. The port paints the game's own symbol out of such a picture and lays one
# of these over its place, tinted with the colour the game's symbol had, so the block keeps the
# game's colour and shape (the owner: "tem que ficar na cor do original"). White on transparent,
# 128 pixels high, as wide as the glyph needs; edges roughened like spray. Into
# assets\button-icons\stencil\: xbox_rt, xbox_lt, xbox_y, xbox_x, key_<name> for the keys
# host/gamepad.cpp names (letters, digits, F keys, number pad, Space, Shift ...) and mouse_left,
# mouse_right, mouse_middle. A bound key with no glyph here keeps the game's picture.
#   .\tools\draw_stencil_glyphs.ps1 [-Out assets\button-icons\stencil] [-Seed 61]
param([string]$Out = 'assets\button-icons\stencil', [int]$Seed = 61)
Add-Type -AssemblyName System.Drawing
$ErrorActionPreference = 'Stop'
$H = 128

# The alpha of a drawn bitmap roughened at its edges: partly covered pixels get a random share,
# and a few specks land just outside the glyph.
function Roughen([Drawing.Bitmap]$bmp, [Random]$rng) {
    $w = $bmp.Width
    $rect = New-Object Drawing.Rectangle 0, 0, $w, $H
    $data = $bmp.LockBits($rect, 'ReadWrite', ([Drawing.Imaging.PixelFormat]::Format32bppArgb))
    $bytes = New-Object byte[] ($w * $H * 4)
    [Runtime.InteropServices.Marshal]::Copy($data.Scan0, $bytes, 0, $bytes.Length)
    $alpha = New-Object byte[] ($w * $H)
    for ($i = 0; $i -lt $alpha.Length; $i++) { $alpha[$i] = $bytes[4 * $i + 3] }
    for ($y = 1; $y -lt $H - 1; $y++) {
        for ($x = 1; $x -lt $w - 1; $x++) {
            $i = $y * $w + $x
            $a = [int]$alpha[$i]
            $near = $alpha[$i - 1] -ge 128 -or $alpha[$i + 1] -ge 128 -or $alpha[$i - $w] -ge 128 -or $alpha[$i + $w] -ge 128
            $edge = $alpha[$i - 1] -lt 128 -or $alpha[$i + 1] -lt 128 -or $alpha[$i - $w] -lt 128 -or $alpha[$i + $w] -lt 128
            if ($a -gt 0 -and $edge) {
                $a = [int]($a * (0.55 + 0.45 * $rng.NextDouble()))
            } elseif ($a -eq 0 -and $near -and $rng.NextDouble() -lt 0.18) {
                $a = 90 + $rng.Next(120)
            }
            $bytes[4 * $i + 3] = [byte]$a
        }
    }
    [Runtime.InteropServices.Marshal]::Copy($bytes, 0, $data.Scan0, $bytes.Length)
    $bmp.UnlockBits($data)
}

function NewBitmap([int]$w) {
    $bmp = New-Object Drawing.Bitmap $w, $H, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.Clear([Drawing.Color]::Transparent)
    return @($bmp, $g)
}

# Text in Bahnschrift Bold, 84% of the height, centred.
function TextGlyph([string]$text, [Random]$rng) {
    $path = New-Object Drawing.Drawing2D.GraphicsPath ([Drawing.Drawing2D.FillMode]::Winding) # the font's strokes overlap
    $family = New-Object Drawing.FontFamily 'Bahnschrift'
    $path.AddString($text, $family, [int][Drawing.FontStyle]::Bold, 100, (New-Object Drawing.PointF 0, 0), [Drawing.StringFormat]::GenericTypographic)
    $box = $path.GetBounds()
    $scale = ($H * 0.84) / $box.Height
    $w = [int][Math]::Ceiling($box.Width * $scale + $H * 0.16)
    $bmp, $g = NewBitmap $w
    $m = New-Object Drawing.Drawing2D.Matrix
    $m.Translate(($w - $box.Width * $scale) / 2, $H * 0.08)
    $m.Scale($scale, $scale)
    $m.Translate(-$box.X, -$box.Y)
    $path.Transform($m)
    $g.FillPath([Drawing.Brushes]::White, $path)
    $g.Dispose()
    Roughen $bmp $rng
    return $bmp
}

# A mouse seen from above: a thick outline, the line between the buttons, and `button` filled.
function MouseGlyph([string]$button, [Random]$rng) {
    $w = [int]($H * 0.7)
    $bmp, $g = NewBitmap $w
    $x0 = $w * 0.12; $x1 = $w * 0.88; $y0 = $H * 0.06; $y1 = $H * 0.94; $r = ($x1 - $x0) / 2
    $body = New-Object Drawing.Drawing2D.GraphicsPath
    $body.AddArc($x0, $y0, 2 * $r, 2 * $r, 180, 180)
    $body.AddLine($x1, $y0 + $r, $x1, $y1 - $r)
    $body.AddArc($x0, $y1 - 2 * $r, 2 * $r, 2 * $r, 0, 180)
    $body.CloseFigure()
    $pen = New-Object Drawing.Pen ([Drawing.Color]::White), ($H * 0.07)
    $g.DrawPath($pen, $body)
    $mid = ($x0 + $x1) / 2; $split = $y0 + $r * 1.15
    $g.DrawLine($pen, $mid, $y0, $mid, $split)
    $g.DrawLine($pen, $x0, $split, $x1, $split)
    $g.SetClip($body)
    $fill = switch ($button) {
        'left' { New-Object Drawing.RectangleF $x0, $y0, ($mid - $x0), ($split - $y0) }
        'right' { New-Object Drawing.RectangleF $mid, $y0, ($x1 - $mid), ($split - $y0) }
        default { New-Object Drawing.RectangleF ($mid - $w * 0.07), ($y0 + $r * 0.25), ($w * 0.14), ($r * 0.6) }
    }
    $g.FillRectangle([Drawing.Brushes]::White, $fill)
    $g.Dispose()
    Roughen $bmp $rng
    return $bmp
}

$dir = Join-Path (Get-Location) $Out
New-Item -ItemType Directory -Force $dir | Out-Null
$labels = [ordered]@{ xbox_rt = 'RT'; xbox_lt = 'LT'; xbox_y = 'Y'; xbox_x = 'X' }
foreach ($c in [char[]]'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789') { $labels["key_$c"] = "$c" }
for ($n = 1; $n -le 12; $n++) { $labels["key_F$n"] = "F$n" }
for ($n = 0; $n -le 9; $n++) { $labels["key_Num$n"] = "N$n" }
$named = @{ Space = 'SPACE'; Tab = 'TAB'; Enter = 'ENTER'; NumEnter = 'ENTER'; LShift = 'SHIFT'; RShift = 'SHIFT'
            LCtrl = 'CTRL'; RCtrl = 'CTRL'; LAlt = 'ALT'; RAlt = 'ALT'; Esc = 'ESC'; Caps = 'CAPS'; Backspace = 'BKSP'
            Delete = 'DEL'; Insert = 'INS'; Home = 'HOME'; End = 'END'; PageUp = 'PGUP'; PageDown = 'PGDN' }
foreach ($k in $named.Keys) { $labels["key_$k"] = $named[$k] }
# The rest of the keys and mouse buttons a binding can show (tenth review, R4: with no glyph a
# keyboard player saw the game's PlayStation symbol).
$more = @{ key_Up = 'UP'; key_Down = 'DOWN'; key_Left = 'LEFT'; key_Right = 'RIGHT'; key_Minus = '-'; key_Equals = '='
           key_Comma = ','; key_Period = '.'; key_Slash = '/'; key_Semicolon = ';'; key_Quote = "'"; key_LBracket = '['
           key_RBracket = ']'; key_Backslash = '\'; key_Grave = '`'; key_NumPlus = 'N+'; key_NumMinus = 'N-'
           mouse_4 = 'M4'; mouse_5 = 'M5'; mouse_wheel_up = 'WHL+'; mouse_wheel_down = 'WHL-' }
foreach ($k in $more.Keys) { $labels[$k] = $more[$k] }
$i = 0
foreach ($name in $labels.Keys) {
    $bmp = TextGlyph $labels[$name] (New-Object Random ($Seed + $i))
    $bmp.Save((Join-Path $dir "$name.png"), [Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose(); $i++
}
foreach ($b in 'left', 'right', 'middle') {
    $bmp = MouseGlyph $b (New-Object Random ($Seed + $i))
    $bmp.Save((Join-Path $dir "mouse_$b.png"), [Drawing.Imaging.ImageFormat]::Png); $bmp.Dispose(); $i++
}
"drew $i glyphs into $dir"
