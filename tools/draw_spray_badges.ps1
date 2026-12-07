# SPDX-License-Identifier: GPL-3.0-or-later
# Draws key and mouse badges in the manner of the game's own prompt badges (as seen, not copied):
# a block of spray paint with uneven sides, drips running off its lower edge and a mist of
# overspray around it, and on it the symbol in stencil (cut with bridges, as through a mask).
# Made from scratch here (shapes, noise, Bahnschrift, Windows' own); nothing comes from the game.
#
#   .\tools\draw_spray_badges.ps1 -Out assets\button-icons\spray
# Writes 256x256 pictures (red, green, blue, alpha):
#   white\key_T.png, white\mouse.png    a white block, the symbol dark on it
#   orange\key_T.png, orange\mouse.png  an orange block, the symbol in white
param([string]$Out = 'assets\button-icons\spray', [string]$Key = 'T', [int]$Seed = 11, [string[]]$Only = @(), [switch]$Redraw, [string]$Name = '', [string]$Label = '')
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent $PSScriptRoot
$dir = if ([IO.Path]::IsPathRooted($Out)) { $Out } else { Join-Path $root $Out }
$N = 1024

function Canvas { $b = New-Object Drawing.Bitmap $N, $N, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($b); $g.SmoothingMode = 'AntiAlias'; $g.Clear([Drawing.Color]::Transparent); return @($b, $g) }
function AlphaOf($bmp) { $d = $bmp.LockBits((New-Object Drawing.Rectangle 0, 0, $N, $N), 'ReadOnly', ([Drawing.Imaging.PixelFormat]::Format32bppArgb))
    $raw = New-Object byte[] ($N * $N * 4); [Runtime.InteropServices.Marshal]::Copy($d.Scan0, $raw, 0, $raw.Length); $bmp.UnlockBits($d)
    $a = New-Object byte[] ($N * $N); for ($i = 0; $i -lt $a.Length; $i++) { $a[$i] = $raw[4 * $i + 3] }; return , $a }
function Noise1([int]$count, [Random]$rng) { $v = New-Object double[] $count; $x = 0.0
    for ($i = 0; $i -lt $count; $i++) { $x = 0.85 * $x + 0.15 * (2 * $rng.NextDouble() - 1); $v[$i] = $x }; return , $v }
function Noise2([int]$cell, [Random]$rng) {
    $gs = [int]($N / $cell) + 2; $grid = New-Object double[] ($gs * $gs)
    for ($i = 0; $i -lt $grid.Length; $i++) { $grid[$i] = 2 * $rng.NextDouble() - 1 }
    $out = New-Object double[] ($N * $N)
    for ($y = 0; $y -lt $N; $y++) { $gy = $y / $cell; $y0 = [Math]::Floor($gy); $fy = $gy - $y0
        for ($x = 0; $x -lt $N; $x++) { $gx = $x / $cell; $x0 = [Math]::Floor($gx); $fx = $gx - $x0; $i = $y0 * $gs + $x0
            $t = $grid[$i] * (1 - $fx) + $grid[$i + 1] * $fx; $b = $grid[$i + $gs] * (1 - $fx) + $grid[$i + $gs + 1] * $fx
            $out[$y * $N + $x] = $t * (1 - $fy) + $b * $fy } }
    return , $out }

# A box blur of an alpha mask (radius r): how much of the block is around a pixel.
function Blur([byte[]]$a, [int]$r) {
    $tmp = New-Object double[] ($N * $N); $out = New-Object double[] ($N * $N); $w = 2 * $r + 1
    for ($y = 0; $y -lt $N; $y++) { $sum = 0.0; $row = $y * $N
        for ($x = -$r; $x -le $r; $x++) { $sum += $a[$row + [Math]::Min([Math]::Max($x, 0), $N - 1)] }
        for ($x = 0; $x -lt $N; $x++) { $tmp[$row + $x] = $sum / $w
            $sum += $a[$row + [Math]::Min($x + $r + 1, $N - 1)] - $a[$row + [Math]::Max($x - $r, 0)] } }
    for ($x = 0; $x -lt $N; $x++) { $sum = 0.0
        for ($y = -$r; $y -le $r; $y++) { $sum += $tmp[[Math]::Min([Math]::Max($y, 0), $N - 1) * $N + $x] }
        for ($y = 0; $y -lt $N; $y++) { $out[$y * $N + $x] = $sum / $w / 255.0
            $sum += $tmp[[Math]::Min($y + $r + 1, $N - 1) * $N + $x] - $tmp[[Math]::Max($y - $r, 0) * $N + $x] } }
    return , $out }

# The paint block: a rectangle whose four sides wander (one noise per side), drips off the lower
# edge; its alpha mask.
function Block([Random]$rng, [float]$x0, [float]$y0, [float]$x1, [float]$y1) {
    $b, $g = Canvas
    $pts = New-Object System.Collections.Generic.List[Drawing.PointF]
    $steps = 60; $amp = ($x1 - $x0) * 0.035
    foreach ($side in 0..3) { $wave = Noise1 $steps $rng
        for ($i = 0; $i -lt $steps; $i++) { $t = $i / $steps; $w = $amp * 3 * $wave[$i]
            switch ($side) {
                0 { $pts.Add((New-Object Drawing.PointF ($x0 + ($x1 - $x0) * $t), ($y0 + $w))) }
                1 { $pts.Add((New-Object Drawing.PointF ($x1 + $w), ($y0 + ($y1 - $y0) * $t))) }
                2 { $pts.Add((New-Object Drawing.PointF ($x1 - ($x1 - $x0) * $t), ($y1 + $w))) }
                3 { $pts.Add((New-Object Drawing.PointF ($x0 + $w), ($y1 - ($y1 - $y0) * $t))) } } } }
    $g.FillPolygon([Drawing.Brushes]::White, $pts.ToArray())
    $g.Dispose(); $a = AlphaOf $b; $b.Dispose(); return , $a }

# Drips: runs of paint off the block's lower edge, each its own: wide where it leaves the block,
# thinning as it runs, a little crooked, a drop at its end; some short, one or two long. Drawn
# solid over the block's sprayed edge (they start inside the block).
function Drips([Random]$rng, [float]$x0, [float]$x1, [float]$y1) {
    $b, $g = Canvas
    $count = $rng.Next(3, 6)
    for ($k = 0; $k -lt $count; $k++) {
        $x = $x0 + ($x1 - $x0) * (0.08 + 0.84 * $rng.NextDouble())
        $len = $N * (0.03 + 0.22 * [Math]::Pow($rng.NextDouble(), 1.8))
        $w = ($x1 - $x0) * (0.016 + 0.03 * $rng.NextDouble())
        $drift = ($rng.NextDouble() - 0.5) * $w * 1.2
        $top = $y1 - $N * 0.035
        $left = New-Object System.Collections.Generic.List[Drawing.PointF]; $right = New-Object System.Collections.Generic.List[Drawing.PointF]
        for ($s = 0; $s -le 20; $s++) { $u = $s / 20.0; $y = $top + ($len + $N * 0.035) * $u
            $cx = $x + $drift * [Math]::Sin($u * 2.2) ; $half = $w / 2 * (1.25 - 0.6 * $u + 0.08 * [Math]::Sin($u * 9 + $k))
            $left.Add((New-Object Drawing.PointF ($cx - $half), $y)); $right.Insert(0, (New-Object Drawing.PointF ($cx + $half), $y)) }
        $left.AddRange($right); $g.FillPolygon([Drawing.Brushes]::White, $left.ToArray())
        $end = $x + $drift * [Math]::Sin(2.2); $r = $w * (0.45 + 0.25 * $rng.NextDouble())
        $g.FillEllipse([Drawing.Brushes]::White, $end - $r, $top + $len + $N * 0.035 - $r, 2 * $r, 2 * $r) }
    $g.Dispose(); $a = AlphaOf $b; $b.Dispose(); return , $a }

# Four arrows from one centre, up, down, left and right: "move it to any side" (the owner's sketch,
# 07/12/2026: the single arrow up did not say "drag, whichever side"). $s is the whole cross's size.
function Cross($g, [float]$cx, [float]$cy, [float]$s) {
    $t = $s * 0.15; $hl = $s * 0.24; $hw = $s * 0.4; $r = $s / 2
    $g.FillRectangle([Drawing.Brushes]::White, $cx - $r + $hl * 0.9, $cy - $t / 2, 2 * ($r - $hl * 0.9), $t)
    $g.FillRectangle([Drawing.Brushes]::White, $cx - $t / 2, $cy - $r + $hl * 0.9, $t, 2 * ($r - $hl * 0.9))
    $tips = @(@($cx, ($cy - $r), 0, 1), @($cx, ($cy + $r), 0, -1), @(($cx - $r), $cy, 1, 0), @(($cx + $r), $cy, -1, 0))
    foreach ($a in $tips) { # the tip, and the base of its head $hl back toward the centre, $hw wide
        $bx = $a[0] + $a[2] * $hl; $by = $a[1] + $a[3] * $hl
        $g.FillPolygon([Drawing.Brushes]::White, [Drawing.PointF[]]@((New-Object Drawing.PointF $a[0], $a[1]),
            (New-Object Drawing.PointF ($bx + $a[3] * $hw / 2), ($by + $a[2] * $hw / 2)),
            (New-Object Drawing.PointF ($bx - $a[3] * $hw / 2), ($by - $a[2] * $hw / 2)))) }
}

# The symbol's mask: the key's letter, or a mouse (or the right stick) with four arrows beside it
# (Cross, since 07/12/2026; one arrow up before); in stencil
# (bridges cut through it, as a mask needs to hold its islands).
function Symbol([string]$what, [float]$x0, [float]$y0, [float]$x1, [float]$y1) {
    $b, $g = Canvas; $w = $x1 - $x0; $h = $y1 - $y0
    $clear = New-Object Drawing.SolidBrush ([Drawing.Color]::Transparent)
    if ($what -eq 'key') {
        $font = New-Object Drawing.Font 'Bahnschrift', ($h * 0.86), ([Drawing.FontStyle]::Bold), ([Drawing.GraphicsUnit]::Pixel)
        $fmt = New-Object Drawing.StringFormat; $fmt.Alignment = 'Center'; $fmt.LineAlignment = 'Center'
        $g.DrawString($Key, $font, [Drawing.Brushes]::White, (New-Object Drawing.RectangleF $x0, ($y0 + $h * 0.04), $w, $h), $fmt)
        # The stencil bridge: a thin gap where the stem meets the bar.
        $g.CompositingMode = 'SourceCopy'; $g.FillRectangle($clear, $x0, $y0 + $h * 0.36, $w, $h * 0.045); $g.CompositingMode = 'SourceOver'
    } elseif ($what.StartsWith('text:')) {
        # A button's letters (A, LB, ...): one letter large, two a little smaller.
        $label = $what.Substring(5)
        $size = if ($label.Length -eq 1) { $h * 0.86 } elseif ($label.Length -eq 2) { $h * 0.62 } elseif ($label -eq 'Tab') { $h * 0.60 } else { $h * 0.44 }
        $font = New-Object Drawing.Font 'Bahnschrift', $size, ([Drawing.FontStyle]::Bold), ([Drawing.GraphicsUnit]::Pixel)
        $fmt = New-Object Drawing.StringFormat; $fmt.Alignment = 'Center'; $fmt.LineAlignment = 'Center'
        if ($label.Length -ge 3) { $fmt.FormatFlags = 'NoWrap' } # three letters on one line (a key's short name)
        $g.DrawString($label, $font, [Drawing.Brushes]::White, (New-Object Drawing.RectangleF $x0, ($y0 + $h * 0.04), $w, $h), $fmt)
    } elseif ($what -eq 'view') {
        # View: two overlapping squares (thick outlines).
        $pen = New-Object Drawing.Pen ([Drawing.Color]::White), ($w * 0.09)
        $s = $w * 0.46
        $g.DrawRectangle($pen, $x0 + $w * 0.14, $y0 + $h * 0.12, $s, $s)
        $g.FillRectangle([Drawing.Brushes]::White, $x0 + $w * 0.4, $y0 + $h * 0.38, $s, $s)
    } elseif ($what -eq 'menu') {
        # Menu: three thick lines.
        foreach ($k in 0..2) { $g.FillRectangle([Drawing.Brushes]::White, $x0 + $w * 0.14, $y0 + $h * (0.16 + 0.27 * $k), $w * 0.72, $h * 0.15) }
    } elseif ($what.StartsWith('dpad')) {
        # The d-pad: a plus; a direction has its arm filled and the others outlined.
        $arm = $w * 0.3; $cx = $x0 + $w / 2; $cy = $y0 + $h / 2; $len = $w * 0.46
        $arms = @{ up = @(($cx - $arm / 2), ($cy - $len), $arm, ($len - $arm / 2)); down = @(($cx - $arm / 2), ($cy + $arm / 2), $arm, ($len - $arm / 2))
                   left = @(($cx - $len), ($cy - $arm / 2), ($len - $arm / 2), $arm); right = @(($cx + $arm / 2), ($cy - $arm / 2), ($len - $arm / 2), $arm) }
        $dir = if ($what -eq 'dpad') { '' } else { $what.Substring(5) }
        $pen = New-Object Drawing.Pen ([Drawing.Color]::White), ($w * 0.05)
        $g.FillRectangle([Drawing.Brushes]::White, $cx - $arm / 2, $cy - $arm / 2, $arm, $arm)
        foreach ($k in $arms.Keys) { $r = $arms[$k]
            if ($dir -eq '' -or $dir -eq $k) { $g.FillRectangle([Drawing.Brushes]::White, $r[0], $r[1], $r[2], $r[3]) }
            else { $g.DrawRectangle($pen, $r[0], $r[1], $r[2], $r[3]) } }
    } elseif ($what -eq 'stick' -or $what -eq 'mouse') {
        # The owner's arrangement (07/12/2026, on the design canvas): the hand low at the left, its
        # bottom a little below the key block's, the four arrows up and to its right, a diagonal
        # pair. Drawn in a fixed frame whatever the box: $u is the key block's body height,
        # ($fx, $fy) the pair's top left; ComposeScannerPlate (src\gpu\prompt_pictures.cpp) lays the
        # picture by the same frame (kBareUnit, kBareLeft, kBareTop), so keep both in step.
        $kBareUnit = 0.62; $kBareLeft = 0.246; $kBareTop = 0.06 # the same names and values as in prompt_pictures.cpp
        $u = $N * $kBareUnit; $fx = $N * $kBareLeft; $fy = $N * $kBareTop
        $cs = $u * 0.59
        Cross $g ($fx + $u * 0.23 + $cs / 2) ($fy + $cs / 2) $cs
        if ($what -eq 'mouse') {
            $mw = $u * 0.30; $mh = $u * 0.59; $mx = $fx; $my = $fy + $u * 0.535
            $p = New-Object Drawing.Drawing2D.GraphicsPath; $r = $mw * 0.48; $d = 2 * $r
            $p.AddArc($mx, $my, $d, $d, 180, 90); $p.AddArc($mx + $mw - $d, $my, $d, $d, 270, 90)
            $p.AddArc($mx + $mw - $d, $my + $mh - $d, $d, $d, 0, 90); $p.AddArc($mx, $my + $mh - $d, $d, $d, 90, 90); $p.CloseFigure()
            $g.FillPath([Drawing.Brushes]::White, $p)
            $g.CompositingMode = 'SourceCopy'
            $cut = New-Object Drawing.Pen ([Drawing.Color]::Transparent), ($mw * 0.1)
            $g.DrawLine($cut, $mx, $my + $mh * 0.42, $mx + $mw, $my + $mh * 0.42)
            $g.DrawLine($cut, $mx + $mw / 2, $my, $mx + $mw / 2, $my + $mh * 0.42)
            $g.CompositingMode = 'SourceOver'
        } else {
            # The right stick in the mouse's place (owner, 07/12/2026: "só deixar o analógico num
            # lugar parecido com o lugar que deixei o Mouse"): a filled disc with an "R" cut in it.
            $d = $u * 0.42; $sx = $fx; $sy = $fy + $u * 1.125 - $d
            $g.FillEllipse([Drawing.Brushes]::White, $sx, $sy, $d, $d)
            $font = New-Object Drawing.Font 'Bahnschrift', ($d * 0.66), ([Drawing.FontStyle]::Bold), ([Drawing.GraphicsUnit]::Pixel)
            $fmt = New-Object Drawing.StringFormat; $fmt.Alignment = 'Center'; $fmt.LineAlignment = 'Center'
            $rp = New-Object Drawing.Drawing2D.GraphicsPath
            $rp.AddString('R', $font.FontFamily, [int][Drawing.FontStyle]::Bold, $d * 0.66, (New-Object Drawing.RectangleF $sx, ($sy + $d * 0.03), $d, $d), $fmt)
            $g.CompositingMode = 'SourceCopy'; $g.FillPath($clear, $rp); $g.CompositingMode = 'SourceOver'
        }
    }
    $g.Dispose(); $a = AlphaOf $b; $b.Dispose(); return , $a }

# The symbol made to look painted by hand: bent a little (its outline follows a slow noise of a
# few pixels), and white paint running off its lower edges in two or three drips that stay on
# the block.
function Paintify([byte[]]$sym, [byte[]]$block, [Random]$rng) {
    $dx = Noise2 70 $rng; $dy = Noise2 70 $rng; $amp = 9
    $out = New-Object byte[] ($N * $N)
    for ($y = 0; $y -lt $N; $y++) { for ($x = 0; $x -lt $N; $x++) { $i = $y * $N + $x
        $sx = [Math]::Min([Math]::Max([int]($x + $amp * $dx[$i]), 0), $N - 1); $sy = [Math]::Min([Math]::Max([int]($y + $amp * $dy[$i]), 0), $N - 1)
        $out[$i] = $sym[$sy * $N + $sx] } }
    # The symbol's lowest row: paint runs only from there (not from under a T's bar).
    $lowest = 0; for ($i = 0; $i -lt $out.Length; $i++) { if ($out[$i] -ge 128) { $lowest = [Math]::Max($lowest, [int][Math]::Floor($i / $N)) } }
    $b, $g = Canvas
    $drips = 0
    for ($try = 0; $try -lt 40 -and $drips -lt 3; $try++) {
        $x = $rng.Next([int]($N * 0.2), [int]($N * 0.8)); $y = $N - 2
        while ($y -gt 0 -and $out[$y * $N + $x] -lt 128) { $y-- }
        if ($y -le 0 -or $y -lt $lowest - $N * 0.025) { continue }
        $len = $N * (0.03 + 0.09 * $rng.NextDouble()); $w = $N * (0.008 + 0.008 * $rng.NextDouble())
        while ($len -gt 0 -and $block[[int][Math]::Min($N - 1, $y + $len) * $N + $x] -lt 128) { $len -= 4 }
        if ($len -lt $N * 0.02) { continue }
        $pen = New-Object Drawing.Pen ([Drawing.Color]::White), $w; $pen.EndCap = 'Round'
        $g.DrawLine($pen, $x, $y - 2, $x, $y + $len)
        $g.FillEllipse([Drawing.Brushes]::White, $x - $w * 0.8, $y + $len - $w * 0.8, $w * 1.6, $w * 1.6)
        $drips++ }
    $g.Dispose(); $d = AlphaOf $b; $b.Dispose()
    for ($i = 0; $i -lt $out.Length; $i++) { if ($d[$i] -gt $out[$i]) { $out[$i] = $d[$i] } }
    return , $out }

# The picture: block paint with grain and overspray, the symbol cut out (white) or painted on (orange).
function Badge([string]$what, [string]$style, [Random]$rng) {
    $bx0 = $N * 0.12; $by0 = $N * 0.1; $bx1 = $N * 0.88; $by1 = $N * 0.74
    $body = Block $rng $bx0 $by0 $bx1 $by1
    $drips = Drips $rng $bx0 $bx1 $by1
    $block = New-Object byte[] ($N * $N); for ($i = 0; $i -lt $block.Length; $i++) { $block[$i] = [Math]::Max($body[$i], $drips[$i]) }
    $sym = if ($what -ne 'mouse') { Symbol $what ($N * 0.22) ($N * 0.18) ($N * 0.78) ($N * 0.66) } else { Symbol $what ($N * 0.28) ($N * 0.23) ($N * 0.72) ($N * 0.6) }
    $soft = Blur $body 22
    $sym = Paintify $sym $block $rng
    $symSoft = Blur $sym 5; $symNear = Blur $sym 16
    $grain = Noise2 5 $rng; $patch = Noise2 90 $rng
    $paint = if ($style -eq 'white') { @(255, 255, 252) } else { @(242, 168, 20) }   # white, not grey (owner, 26/11/2026: grey is hard to see)
    $raw = New-Object byte[] ($N * $N * 4)
    for ($i = 0; $i -lt $N * $N; $i++) {
        $x = $i % $N; $y = [int][Math]::Floor($i / $N)
        $ba = $block[$i]; $sa = $sym[$i]
        # Overspray: specks around the block, densest near its edge (a crude distance by sampling).
        # The sprayed edge: around the block's outline the paint lands as dots, the more the deeper inside.
        $b = $soft[$i]
        if ($b -gt 0.04 -and $b -lt 0.92 -and $drips[$i] -lt 128) {   # (the drips stay solid runs)
            if ($rng.NextDouble() -gt [Math]::Pow($b, 1.6)) { if ($ba -ge 128 -and $sa -ge 128 -and $style -ne 'white') { } else { continue } }
        }
        if ($ba -lt 128 -and $b -gt 0.04) { $ba = 200 }
        if ($ba -lt 128) {
            if ($rng.NextDouble() -lt 0.02) {
                $near = 0; foreach ($o in 12, 24, 40) { foreach ($q in ($i - $o), ($i + $o), ($i - $o * $N), ($i + $o * $N)) {
                    if ($q -ge 0 -and $q -lt $N * $N -and $block[$q] -ge 128) { $near += (48 - $o) } } }
                if ($rng.NextDouble() -lt $near / 220.0) { $c = $paint; $raw[4 * $i] = $c[2]; $raw[4 * $i + 1] = $c[1]; $raw[4 * $i + 2] = $c[0]; $raw[4 * $i + 3] = 235 } }
            continue }
        # Paint with grain and patches (uneven density), a little darker near the edges of the patches.
        $tone = if ($style -eq 'white') { 0.95 + 0.03 * $grain[$i] + 0.02 * $patch[$i] } else { 0.86 + 0.08 * $grain[$i] + 0.06 * $patch[$i] }
        $alpha = if ($style -eq 'white') { 255 } else { [Math]::Min(255, 205 + 50 * (0.5 + 0.5 * $patch[$i])) }
        $r = $paint[0] * $tone; $gg = $paint[1] * $tone; $bb = $paint[2] * $tone
        # The symbol: sprayed white through the mask, its edge landing as dots, a little white mist around it.
        $ss = $symSoft[$i]
        $white = ($ss -ge 0.9) -or ($ss -gt 0.08 -and $rng.NextDouble() -lt [Math]::Pow($ss, 1.4)) -or
                 ($ss -le 0.08 -and $symNear[$i] -gt 0.03 -and $rng.NextDouble() -lt 0.04 * $symNear[$i])
        if ($white) {
            if ($style -eq 'white') { $r = 16; $gg = 16; $bb = 18; $alpha = 255 }   # the symbol: solid dark (it was a hole, and the scene showed through)
            else { $w8 = 0.94 + 0.06 * $grain[$i]; $r = 252 * $w8; $gg = 250 * $w8; $bb = 244 * $w8; $alpha = 255 }
        }
        $raw[4 * $i] = [byte][Math]::Min(255, $bb); $raw[4 * $i + 1] = [byte][Math]::Min(255, $gg)
        $raw[4 * $i + 2] = [byte][Math]::Min(255, $r); $raw[4 * $i + 3] = [byte]$alpha
    }
    return , $raw }

# The symbol alone, sprayed white with no block under it (to go straight on the game's dark plate):
# the same bend, sprayed edge, white mist and drips as on the blocks.
function Bare([string]$what, [Random]$rng) {
    $sym = if ($what -eq 'key') { Symbol $what ($N * 0.22) ($N * 0.18) ($N * 0.78) ($N * 0.66) } else { Symbol $what ($N * 0.2) ($N * 0.16) ($N * 0.8) ($N * 0.68) }
    $all = New-Object byte[] ($N * $N); for ($i = 0; $i -lt $all.Length; $i++) { $all[$i] = 255 }
    $sym = Paintify $sym $all $rng
    $soft = Blur $sym 5; $near = Blur $sym 16; $grain = Noise2 5 $rng
    $raw = New-Object byte[] ($N * $N * 4)
    for ($i = 0; $i -lt $N * $N; $i++) { $ss = $soft[$i]
        $white = ($ss -ge 0.9) -or ($ss -gt 0.08 -and $rng.NextDouble() -lt [Math]::Pow($ss, 1.4)) -or
                 ($ss -le 0.08 -and $near[$i] -gt 0.03 -and $rng.NextDouble() -lt 0.04 * $near[$i])
        if ($white) { $w8 = 0.94 + 0.06 * $grain[$i]
            $raw[4 * $i] = [byte](244 * $w8); $raw[4 * $i + 1] = [byte](250 * $w8); $raw[4 * $i + 2] = [byte](252 * $w8); $raw[4 * $i + 3] = 255 } }
    return , $raw }

function Save([byte[]]$raw, [string]$path) {
    $big = New-Object Drawing.Bitmap $N, $N, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $d = $big.LockBits((New-Object Drawing.Rectangle 0, 0, $N, $N), 'WriteOnly', ([Drawing.Imaging.PixelFormat]::Format32bppArgb))
    [Runtime.InteropServices.Marshal]::Copy($raw, 0, $d.Scan0, $raw.Length); $big.UnlockBits($d)
    $small = New-Object Drawing.Bitmap 256, 256, ([Drawing.Imaging.PixelFormat]::Format32bppArgb)
    $g = [Drawing.Graphics]::FromImage($small); $g.InterpolationMode = 'HighQualityBicubic'; $g.Clear([Drawing.Color]::Transparent)
    $g.DrawImage($big, 0, 0, 256, 256); $g.Dispose(); New-Item -ItemType Directory -Force (Split-Path $path) | Out-Null
    $small.Save($path, [Drawing.Imaging.ImageFormat]::Png); $small.Dispose(); $big.Dispose() }

# What is drawn (-Only picks a set): the keyboard's scanner pair (spray\white\key_<Key>.png and
# spray\bare\mouse.png), the Xbox-style controller's scanner pair (spray\white\xbox_view.png and
# spray\bare\stick.png), and the Xbox-style icons for the glyph atlas (xbox\xbox_*.png).
$sets = if ($Only) { $Only } else { @('keyboard', 'xbox-scanner', 'xbox-icons') }
if ($sets -contains 'keyboard') {
    Save (Badge 'key' 'white' (New-Object Random ($Seed + 21))) (Join-Path $dir "white\key_$Key.png"); "drew white\key_$Key.png"
    Save (Bare 'mouse' (New-Object Random ($Seed + 35))) (Join-Path $dir 'bare\mouse.png'); 'drew bare\mouse.png'
}
# The touch pad's press on the keyboard (the HUD's touch pad plate): Tab, the default key.
if ($sets -contains 'touch-press') {
    Save (Badge 'text:Tab' 'white' (New-Object Random ($Seed + 27))) (Join-Path $dir 'white\key_Tab.png'); 'drew white\key_Tab.png'
}
if ($sets -contains 'bare') { # the two moving-hand symbols only (the key blocks stay as they are)
    Save (Bare 'mouse' (New-Object Random ($Seed + 35))) (Join-Path $dir 'bare\mouse.png'); 'drew bare\mouse.png'
    Save (Bare 'stick' (New-Object Random ($Seed + 35))) (Join-Path $dir 'bare\stick.png'); 'drew bare\stick.png'
}
if ($sets -contains 'xbox-scanner') {
    Save (Badge 'view' 'white' (New-Object Random ($Seed + 41))) (Join-Path $dir 'white\xbox_view.png'); 'drew white\xbox_view.png'
    Save (Bare 'stick' (New-Object Random ($Seed + 35))) (Join-Path $dir 'bare\stick.png'); 'drew bare\stick.png'
}
if ($sets -contains 'xbox-icons') {
    $xbox = Join-Path (Split-Path $dir) 'xbox'
    $icons = [ordered]@{ xbox_a = 'text:A'; xbox_b = 'text:B'; xbox_x = 'text:X'; xbox_y = 'text:Y'; xbox_lb = 'text:LB'; xbox_rb = 'text:RB'
                         xbox_lt = 'text:LT'; xbox_rt = 'text:RT'; xbox_ls = 'text:LS'; xbox_rs = 'text:RS'; xbox_view = 'view'; xbox_menu = 'menu'
                         xbox_dpad = 'dpad'; xbox_up = 'dpad_up'; xbox_down = 'dpad_down'; xbox_left = 'dpad_left'; xbox_right = 'dpad_right' }
    $k = 0
    foreach ($name in $icons.Keys) { Save (Badge $icons[$name] 'white' (New-Object Random ($Seed + 50 + $k))) (Join-Path $xbox "$name.png"); "drew xbox\$name.png"; $k++ }
}

# Every key of the keyboard as a white sprayed block (spray\white\key_<name>.png): the touch pad's
# press and the scanner's finger can be bound to any key in the controls window, and the block on
# screen must stay in the game's sprayed look whatever the key (owner, 04/12/2026, of a clean "H"
# key cap in the DRAIN prompt: "ta na estetica errada, deveria estar pixado"). A set of its own
# (-Only all-keys): about a hundred pictures, minutes of drawing. Keys already drawn (R, T, Tab,
# X, Z) are left as they are unless -Redraw.
if ($sets -contains 'all-keys') {
    $labels = [ordered]@{}
    foreach ($c in [char[]]'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789') { $labels["key_$c"] = "$c" }
    1..12 | ForEach-Object { $labels["key_F$_"] = "F$_" }
    $labels += [ordered]@{
        key_Space = 'SPC'; key_Enter = 'ENT'; key_Esc = 'ESC'; key_Tab = 'Tab'; key_Backspace = 'BKS'
        key_Caps = 'CAP'; key_LShift = 'SHF'; key_RShift = 'RSH'; key_LCtrl = 'CTL'; key_RCtrl = 'RCT'
        key_LAlt = 'ALT'; key_RAlt = 'RAL'; key_Insert = 'INS'; key_Delete = 'DEL'; key_Home = 'HOM'
        key_End = 'END'; key_PageUp = 'PGU'; key_PageDown = 'PGD'
        key_NumPlus = 'N+'; key_NumMinus = 'N-'; key_NumEnter = 'NEN'
        key_Minus = '-'; key_Equals = '='; key_Comma = ','; key_Period = '.'; key_Slash = '/'; key_Semicolon = ';'
        key_Quote = "'"; key_LBracket = '['; key_RBracket = ']'; key_Backslash = '\'; key_Grave = '`'
        key_Up = 'UP'; key_Down = 'DN'; key_Left = 'LT'; key_Right = 'RT'
    }
    0..9 | ForEach-Object { $labels["key_Num$_"] = "N$_" }
    $n = 0
    foreach ($name in $labels.Keys) {
        $path = Join-Path $dir "white\$name.png"
        if ((Test-Path $path) -and -not $Redraw) { continue }
        # One block a process: the drawing keeps state between two blocks of one run (a second
        # block came out as noise on 04/12/2026).
        & (Get-Process -Id $PID).Path -NoProfile -File $PSCommandPath -Out $Out -Seed $Seed -Only one-key -Name $name -Label $labels[$name] | Out-Null
        $n++
    }
    "drew $n key blocks in white\"
}
if ($sets -contains 'one-key') {
    if ($Label.Length -eq 1) { $Key = $Label; $badge = Badge 'key' 'white' (New-Object Random ($Seed + 21)) }
    else { $badge = Badge "text:$Label" 'white' (New-Object Random ($Seed + 27)) }
    Save $badge (Join-Path $dir "white\$Name.png"); "drew white\$Name.png"
}
