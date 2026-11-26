# SPDX-License-Identifier: GPL-3.0-or-later
# Draws prompt symbols for the game's prompt pictures (white on transparent), made from scratch
# here, legible first and rough second: bold, simple silhouettes (a keycap with its letter, a mouse
# with its two buttons and wheel, a short arrow beside it) drawn at four times the size; then only
# their edges are roughened (a fine noise on the outline, a few dry specks in the fill), never the
# letter's skeleton, and they are scaled down. Nothing comes from the game.
#
#   .\tools\draw_brush_icons.ps1 -Out assets\button-icons\brush
# Writes, for the hand scanner (hold the finger key, move the mouse):
#   A\scanner_keyboard.png       outlined keycap "T" + mouse + arrow up (256x256)
#   B\scanner_keyboard.png       filled keycap (dark "T" cut out) + mouse + arrow up (256x256)
#   badge\scanner_keyboard.png   a small badge (filled keycap + mouse) for a corner of the game's
#                                own fingerprint (256x256, in its lower right quarter)
param([string]$Out = 'assets\button-icons\brush', [string]$Key = 'T', [int]$Seed = 7)
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent $PSScriptRoot
$dir = if ([IO.Path]::IsPathRooted($Out)) { $Out } else { Join-Path $root $Out }
$N = 1024
$white = [Drawing.Brushes]::White
$clear = New-Object Drawing.SolidBrush ([Drawing.Color]::Transparent)

function New-Canvas { $b = New-Object Drawing.Bitmap $N, $N, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($b); $g.SmoothingMode = 'AntiAlias'; $g.TextRenderingHint = 'AntiAliasGridFit'
    $g.Clear([Drawing.Color]::Transparent); return @($b, $g) }
function RoundRect([float]$x, [float]$y, [float]$w, [float]$h, [float]$r) {
    $p = New-Object Drawing.Drawing2D.GraphicsPath; $d = 2 * $r
    $p.AddArc($x, $y, $d, $d, 180, 90); $p.AddArc($x + $w - $d, $y, $d, $d, 270, 90)
    $p.AddArc($x + $w - $d, $y + $h - $d, $d, $d, 0, 90); $p.AddArc($x, $y + $h - $d, $d, $d, 90, 90)
    $p.CloseFigure(); return $p }

# A keycap at (x, y), side s: outlined with the letter in white, or filled with the letter cut out.
function Keycap($g, [float]$x, [float]$y, [float]$s, [bool]$filled) {
    $path = RoundRect $x $y $s $s ($s * 0.18)
    $font = New-Object Drawing.Font 'Bahnschrift', ($s * 0.82), ([Drawing.FontStyle]::Bold), ([Drawing.GraphicsUnit]::Pixel)
    $fmt = New-Object Drawing.StringFormat; $fmt.Alignment = 'Center'; $fmt.LineAlignment = 'Center'
    $box = New-Object Drawing.RectangleF $x, ($y + $s * 0.03), $s, $s
    if ($filled) {
        $g.FillPath($white, $path)
        $g.CompositingMode = 'SourceCopy'; $g.DrawString($Key, $font, $clear, $box, $fmt); $g.CompositingMode = 'SourceOver'
    } else {
        $pen = New-Object Drawing.Pen ([Drawing.Color]::White), ($s * 0.1); $g.DrawPath($pen, $path)
        $g.DrawString($Key, $font, $white, $box, $fmt)
    }
}

# A mouse at (x, y), width w: a filled body, its two buttons parted by a line, the wheel cut out.
function Mouse($g, [float]$x, [float]$y, [float]$w) {
    $h = $w * 1.45
    $body = RoundRect $x $y $w $h ($w * 0.48)
    $g.FillPath($white, $body)
    $g.CompositingMode = 'SourceCopy'
    $cut = New-Object Drawing.Pen ([Drawing.Color]::Transparent), ($w * 0.09)
    $g.DrawLine($cut, $x, $y + $h * 0.42, $x + $w, $y + $h * 0.42)        # the buttons' lower edge
    $g.DrawLine($cut, $x + $w / 2, $y, $x + $w / 2, $y + $h * 0.42)        # between the two buttons
    $g.FillPath($clear, (RoundRect ($x + $w * 0.4) ($y + $h * 0.12) ($w * 0.2) ($h * 0.2) ($w * 0.1)))  # the wheel's slot
    $g.FillPath($white, (RoundRect ($x + $w * 0.445) ($y + $h * 0.14) ($w * 0.11) ($h * 0.15) ($w * 0.05))) # the wheel
    $g.CompositingMode = 'SourceOver'
    Cable $g ($x + $w / 2) $y $w
}

# A mouse's cable: a short curved tail up from the middle of its top (what says "mouse" at a glance).
function Cable($g, [float]$cx, [float]$top, [float]$w) {
    $pen = New-Object Drawing.Pen ([Drawing.Color]::White), ($w * 0.12); $pen.StartCap = 'Round'; $pen.EndCap = 'Round'
    $g.DrawBezier($pen, $cx, $top, $cx, ($top - $w * 0.25), ($cx + $w * 0.3), ($top - $w * 0.2), ($cx + $w * 0.3), ($top - $w * 0.45))
}

# A short bold arrow pointing up, its box at (x, y), w x h.
function ArrowUp($g, [float]$x, [float]$y, [float]$w, [float]$h) {
    $shaft = $w * 0.34; $head = $h * 0.45
    $g.FillRectangle($white, $x + ($w - $shaft) / 2, $y + $head * 0.9, $shaft, $h - $head * 0.9)
    $pts = [Drawing.PointF[]]@((New-Object Drawing.PointF ($x + $w / 2), $y), (New-Object Drawing.PointF ($x + $w), ($y + $head)),
                               (New-Object Drawing.PointF $x, ($y + $head)))
    $g.FillPolygon($white, $pts)
}

function Alpha-Of($bmp) { $data = $bmp.LockBits((New-Object Drawing.Rectangle 0, 0, $N, $N), 'ReadOnly', ([Drawing.Imaging.PixelFormat]::Format32bppArgb))
    $raw = New-Object byte[] ($N * $N * 4); [Runtime.InteropServices.Marshal]::Copy($data.Scan0, $raw, 0, $raw.Length); $bmp.UnlockBits($data)
    $a = New-Object byte[] ($N * $N); for ($i = 0; $i -lt $a.Length; $i++) { $a[$i] = $raw[4 * $i + 3] }; return , $a }

# Rough edges only: the outline moved by a fine noise of a few pixels (at 4x), a few dry specks
# inside large fills; the shapes' skeleton stays where it is.
function Roughen([byte[]]$a, [Random]$rng) {
    $cell = 6; $gsz = [int]($N / $cell) + 2; $grid = New-Object double[] ($gsz * $gsz)
    for ($i = 0; $i -lt $grid.Length; $i++) { $grid[$i] = $rng.NextDouble() - 0.5 }
    $out = New-Object byte[] ($N * $N)
    for ($y = 1; $y -lt $N - 1; $y++) { for ($x = 1; $x -lt $N - 1; $x++) { $i = $y * $N + $x
        $v = $a[$i]
        if (($v -gt 0 -and $v -lt 255) -or $a[$i - 1] -ne $a[$i + 1] -or $a[$i - $N] -ne $a[$i + $N]) {   # near an edge
            $wiggle = $grid[[int]($y / $cell) * $gsz + [int]($x / $cell)]
            $v = if ($v + 300 * $wiggle -gt 128) { 255 } else { 0 } }
        $out[$i] = [byte]$v } }
    # dry specks: a few small holes in the fill
    for ($k = 0; $k -lt 12; $k++) { $cx = $rng.Next(8, $N - 8); $cy = $rng.Next(8, $N - 8)
        if ($a[$cy * $N + $cx] -eq 255) { for ($dy = -4; $dy -le 4; $dy++) { for ($dx = -4; $dx -le 4; $dx++) {
            if ($dx * $dx + $dy * $dy -le 6) { $out[($cy + $dy) * $N + $cx + $dx] = 0 } } } } }
    return , $out }

function Save-Alpha([byte[]]$a, [string]$path) {
    $big = New-Object Drawing.Bitmap $N, $N, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $raw = New-Object byte[] ($N * $N * 4); for ($i = 0; $i -lt $a.Length; $i++) { $raw[4 * $i] = 255; $raw[4 * $i + 1] = 255; $raw[4 * $i + 2] = 255; $raw[4 * $i + 3] = $a[$i] }
    $data = $big.LockBits((New-Object Drawing.Rectangle 0, 0, $N, $N), 'WriteOnly', ([Drawing.Imaging.PixelFormat]::Format32bppArgb))
    [Runtime.InteropServices.Marshal]::Copy($raw, 0, $data.Scan0, $raw.Length); $big.UnlockBits($data)
    $small = New-Object Drawing.Bitmap 256, 256, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($small); $g.InterpolationMode = 'HighQualityBicubic'; $g.Clear([Drawing.Color]::Transparent)
    $g.DrawImage($big, 0, 0, 256, 256); $g.Dispose(); New-Item -ItemType Directory -Force (Split-Path $path) | Out-Null
    $small.Save($path, [Drawing.Imaging.ImageFormat]::Png); $small.Dispose(); $big.Dispose() }

# A mouse drawn bolder for small sizes: a thick outline, one line between the buttons, the wheel
# as a short thick stroke; at (x, y), width w.
function MouseBold($g, [float]$x, [float]$y, [float]$w) {
    $h = $w * 1.45
    $pen = New-Object Drawing.Pen ([Drawing.Color]::White), ($w * 0.16)
    $g.DrawPath($pen, (RoundRect $x $y $w $h ($w * 0.48)))
    $thin = New-Object Drawing.Pen ([Drawing.Color]::White), ($w * 0.12)
    $g.DrawLine($thin, $x + $w / 2, $y, $x + $w / 2, $y + $h * 0.40)
    $wheel = New-Object Drawing.Pen ([Drawing.Color]::White), ($w * 0.2); $wheel.StartCap = 'Round'; $wheel.EndCap = 'Round'
    $g.DrawLine($wheel, $x + $w / 2, $y + $h * 0.16, $x + $w / 2, $y + $h * 0.28)
    Cable $g ($x + $w / 2) $y $w
}

# The badge's parts one by one (parts\<name>.png), each filling its 256x256 picture: the keycap,
# the filled mouse, the bold mouse, the arrow. The composition (where each goes on the plate) is
# the port's (textures.cpp).
$parts = [ordered]@{
    'key_T'      = { param($g) Keycap $g ($N * 0.04) ($N * 0.04) ($N * 0.92) $true }
    'mouse_fill' = { param($g) Mouse $g ($N * 0.22) ($N * 0.2) ($N * 0.54) }
    'mouse_bold' = { param($g) MouseBold $g ($N * 0.24) ($N * 0.22) ($N * 0.52) }
    'arrow_up'   = { param($g) ArrowUp $g ($N * 0.25) ($N * 0.04) ($N * 0.5) ($N * 0.92) }
}
foreach ($name in $parts.Keys) {
    $b, $g = New-Canvas
    & $parts[$name] $g
    $g.Dispose(); $a = Alpha-Of $b; $b.Dispose()
    $a = Roughen $a (New-Object Random $Seed)
    Save-Alpha $a (Join-Path $dir "parts\$name.png"); "drew parts\$name.png"
}

# A box blur of an alpha array (side n, radius r), across then down.
function Blur([byte[]]$a, [int]$n, [int]$r) {
    $tmp = New-Object double[] ($n * $n); $out = New-Object byte[] ($n * $n); $w = 2 * $r + 1
    for ($y = 0; $y -lt $n; $y++) { $sum = 0.0; $row = $y * $n
        for ($x = -$r; $x -le $r; $x++) { $sum += $a[$row + [Math]::Min([Math]::Max($x, 0), $n - 1)] }
        for ($x = 0; $x -lt $n; $x++) { $tmp[$row + $x] = $sum / $w
            $sum += $a[$row + [Math]::Min($x + $r + 1, $n - 1)] - $a[$row + [Math]::Max($x - $r, 0)] } }
    for ($x = 0; $x -lt $n; $x++) { $sum = 0.0
        for ($y = -$r; $y -le $r; $y++) { $sum += $tmp[[Math]::Min([Math]::Max($y, 0), $n - 1) * $n + $x] }
        for ($y = 0; $y -lt $n; $y++) { $out[$y * $n + $x] = [byte][Math]::Min(255, [Math]::Round($sum / $w))
            $sum += $tmp[[Math]::Min($y + $r + 1, $n - 1) * $n + $x] - $tmp[[Math]::Max($y - $r, 0) * $n + $x] } }
    return , $out
}

# Smooth noise: random values on a grid of `cell` pixels, mixed bilinearly; -1..1.
function Noise([int]$n, [int]$cell, [Random]$rng) {
    $gs = [int]($n / $cell) + 2; $grid = New-Object double[] ($gs * $gs)
    for ($i = 0; $i -lt $grid.Length; $i++) { $grid[$i] = 2 * $rng.NextDouble() - 1 }
    $out = New-Object double[] ($n * $n)
    for ($y = 0; $y -lt $n; $y++) { $gy = $y / $cell; $y0 = [Math]::Floor($gy); $fy = $gy - $y0
        for ($x = 0; $x -lt $n; $x++) { $gx = $x / $cell; $x0 = [Math]::Floor($gx); $fx = $gx - $x0; $i = $y0 * $gs + $x0
            $top = $grid[$i] * (1 - $fx) + $grid[$i + 1] * $fx; $bottom = $grid[$i + $gs] * (1 - $fx) + $grid[$i + $gs + 1] * $fx
            $out[$y * $n + $x] = $top * (1 - $fy) + $bottom * $fy } }
    return , $out
}

# Sprayed-stencil dirt, at strength s (0.5 light, 1 medium), as described by the owner from the
# game's sprayed emblems (in words; nothing taken from them): crisp but slightly broken outer
# edges, a grainy uneven fill with a few thin streaks where the paint is thinner, a soft halo of
# overspray speckles fading out a few pixels from the edge plus a few larger droplets, and at
# medium a small drip. Legibility first: the dirt touches only the fill and the OUTER edge; the
# halo goes only where the picture is truly outside the shape (reached from the border), never
# into a letter cut out of a keycap or a mouse's dividing line, and the fill never drops below
# 60% so the strokes keep their contrast.
function Dirty([byte[]]$a, [double]$s, [Random]$rng) {
    $count = $N * $N
    # Outside: transparent pixels reached from the border (flood fill); holes stay protected.
    $outside = New-Object bool[] $count
    $queue = New-Object 'System.Collections.Generic.Queue[int]'
    for ($i = 0; $i -lt $N; $i++) { foreach ($p in $i, (($N - 1) * $N + $i), ($i * $N), ($i * $N + $N - 1)) {
        if ($a[$p] -lt 128 -and -not $outside[$p]) { $outside[$p] = $true; $queue.Enqueue($p) } } }
    while ($queue.Count -gt 0) { $p = $queue.Dequeue(); $x = $p % $N
        foreach ($q in ($p - 1), ($p + 1), ($p - $N), ($p + $N)) {
            if ($q -lt 0 -or $q -ge $count) { continue }
            if (($q -eq $p - 1 -and $x -eq 0) -or ($q -eq $p + 1 -and $x -eq $N - 1)) { continue }
            if (-not $outside[$q] -and $a[$q] -lt 128) { $outside[$q] = $true; $queue.Enqueue($q) } } }
    $near = Blur $a $N 26     # how close to the shape a pixel is (for the halo)
    $clumps = Noise $N 4 $rng     # spray grain in clumps that survive the scaling down
    $density = Noise $N 70 $rng   # uneven paint, -1..1
    $out = New-Object byte[] $count
    $notches = New-Object System.Collections.Generic.List[int]
    for ($i = 0; $i -lt $count; $i++) {
        $v = [double]$a[$i]
        if ($v -ge 128) {
            # Fill: fine grain and uneven density, never below 60% (the strokes keep their contrast).
            $grain = 0.5 + 0.5 * $clumps[$i]
            $v = 255 * [Math]::Max(0.6, 1 - $s * (0.3 * $grain + 0.2 * (0.5 + 0.5 * $density[$i])))
            # A broken outer edge: a pixel next to the outside may be eaten.
            $x = $i % $N
            $edge = ($x -gt 0 -and $outside[$i - 1]) -or ($x -lt $N - 1 -and $outside[$i + 1]) -or
                    ($i -ge $N -and $outside[$i - $N]) -or ($i + $N -lt $count -and $outside[$i + $N])
            # (not beside a thin gap such as a mouse's dividing line: there the shape is all around)
            if ($edge -and $near[$i] -lt 185 -and $rng.NextDouble() -lt 0.03 * $s) { $notches.Add($i) }
        } elseif ($outside[$i]) {
            # Overspray halo: speckles denser near the edge, gone within a few pixels.
            $d = $near[$i] / 255.0
            $v = if ($d -gt 0.02 -and $near[$i] -lt 140 -and $rng.NextDouble() -lt $s * 0.12 * [Math]::Pow($d, 1.5)) { 1 } else { 0 }   # a speck seed (grown below)
        } else { $v = 0 }   # a protected hole: stays clear
        $out[$i] = [byte]$v
    }
    # Specks grown to 3x3 dots (outside only); notches cut into the outer edge (fill only).
    for ($i = $N + 1; $i -lt $count - $N - 1; $i++) { if ($out[$i] -eq 1) { $v = [byte](150 + 105 * $rng.NextDouble())
        foreach ($j in ($i - $N - 1), ($i - $N), ($i - $N + 1), ($i - 1), $i, ($i + 1), ($i + $N - 1), ($i + $N), ($i + $N + 1)) { if ($outside[$j]) { $out[$j] = $v } } } }
    foreach ($i in $notches) { $cx = $i % $N; $cy = [int][Math]::Floor($i / $N); $r = $rng.Next(3, 7)
        for ($dy = -$r; $dy -le $r; $dy++) { for ($dx = -$r; $dx -le $r; $dx++) { $j = ($cy + $dy) * $N + $cx + $dx
            if ($dx * $dx + $dy * $dy -le $r * $r -and $j -ge 0 -and $j -lt $count -and $a[$j] -ge 128) { $out[$j] = 0 } } } }
    # Thin streaks where the paint is thinner (inside the fill only, mostly across).
    for ($k = 0; $k -lt [int](6 * $s); $k++) {
        $y = $rng.Next(20, $N - 20); $x0 = $rng.Next(0, $N); $len = $rng.Next(60, 220)
        for ($x = $x0; $x -lt [Math]::Min($N, $x0 + $len); $x++) { $yy = $y + [int](3 * [Math]::Sin($x / 40.0))
            for ($t = 0; $t -lt 3; $t++) { $i = ($yy + $t) * $N + $x
                if ($a[$i] -ge 128) { $out[$i] = [byte]([Math]::Max(153, $out[$i] * 0.7)) } } } }
    # A few larger droplets just outside the shape.
    for ($k = 0; $k -lt [int](14 * $s); $k++) {
        for ($try = 0; $try -lt 200; $try++) { $i = $rng.Next(0, $count)
            if ($outside[$i] -and $near[$i] -gt 20 -and $near[$i] -lt 80) { break } }
        $cx = $i % $N; $cy = [int]($i / $N); $r = $rng.Next(5, 12)
        for ($dy = -$r; $dy -le $r; $dy++) { for ($dx = -$r; $dx -le $r; $dx++) { $j = ($cy + $dy) * $N + $cx + $dx
            if ($dx * $dx + $dy * $dy -le $r * $r -and $j -ge 0 -and $j -lt $count -and $outside[$j]) { $out[$j] = 235 } } } }
    # Medium: a small drip down from the shape's lowest edge.
    if ($s -ge 1) {
        for ($k = 0; $k -lt 2; $k++) {
            $x = $rng.Next([int]($N * 0.3), [int]($N * 0.7)); $y = $N - 1
            while ($y -gt 0 -and $a[$y * $N + $x] -lt 128) { $y-- }
            if ($y -le 0) { continue }
            $len = $rng.Next(25, 60)
            for ($t = 1; $t -le $len -and $y + $t -lt $N - 2; $t++) { $w = if ($t -gt $len - 6) { 5 } else { 3 }
                for ($dx = -$w; $dx -le $w; $dx++) { $j = ($y + $t) * $N + $x + $dx
                    if ($outside[$j]) { $out[$j] = 230 } } } }
    }
    return , $out
}

foreach ($strength in @(@('light', 0.5), @('medium', 1.0))) {
    foreach ($name in 'key_T', 'mouse_fill', 'arrow_up') {
        $b, $g = New-Canvas
        & $parts[$name] $g
        $g.Dispose(); $a = Alpha-Of $b; $b.Dispose()
        $a = Dirty $a $strength[1] (New-Object Random ($Seed + $name.Length))
        Save-Alpha $a (Join-Path $dir "parts-$($strength[0])\$name.png"); "drew parts-$($strength[0])\$name.png"
    }
}

foreach ($variant in 'A', 'B', 'badge') {
    $b, $g = New-Canvas
    if ($variant -eq 'badge') {
        # The lower right quarter: a filled keycap and a mouse, small, side by side.
        Keycap $g ($N * 0.52) ($N * 0.66) ($N * 0.26) $true
        Mouse $g ($N * 0.81) ($N * 0.64) ($N * 0.18)
    } else {
        Keycap $g ($N * 0.02) ($N * 0.27) ($N * 0.46) ($variant -eq 'B')
        Mouse $g ($N * 0.55) ($N * 0.2) ($N * 0.29)
        ArrowUp $g ($N * 0.86) ($N * 0.22) ($N * 0.13) ($N * 0.36)
    }
    $g.Dispose(); $a = Alpha-Of $b; $b.Dispose()
    $a = Roughen $a (New-Object Random $Seed)
    Save-Alpha $a (Join-Path $dir "$variant\scanner_keyboard.png"); "drew $variant\scanner_keyboard.png"
}
