# SPDX-License-Identifier: GPL-3.0-or-later
# The owner's page (AGENTS.md rule 8): local\progress\painel.html, in plain Portuguese, dark, with no
# internet needed (everything inline). It is made from two sources only, so nobody keeps it by hand:
#   - the "Open now" table of docs\DEVELOPMENT.md: the rows whose "Who" is "você" (for him to test or
#     decide) and the others (open problems), with their "Para o dono" line;
#   - local\progress\speed.csv (written by tools\speed.ps1): FPS per scene over time, a chart, and the
#     change behind each jump (the row's own note, else the subject of its commit).
#   - local\progress\proofs\<name>\ (the owner's rule 3.8 of 11/12/2026: each approved picture proof
#     on his page, before and after side by side): before-after.png, caption.txt (pt-BR: the first line
#     is the title, the rest a short text), and video.mp4 when there is one; newest first.
# build.ps1 and speed.ps1 run it at their end.
#   .\tools\owner-page.ps1            prints one line: where the page is
param([string]$Out = "")

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root "local\progress\painel.html" }
New-Item -ItemType Directory -Force (Split-Path $Out) | Out-Null
function Esc([string]$t) { [Net.WebUtility]::HtmlEncode($t) }

# ---- "Open now" ----
$mine = [Collections.Generic.List[object]]::new(); $his = [Collections.Generic.List[object]]::new()
$inside = $false
foreach ($line in [IO.File]::ReadAllLines((Join-Path $root "docs\DEVELOPMENT.md"))) {
    if ($line -match '^## Open now') { $inside = $true; continue }
    if ($inside -and $line -match '^## ') { break }
    if (-not $inside -or $line -notmatch '^\|' -or $line -match '^\|\s*(Item|---)') { continue }
    $cells = $line.Trim().Trim('|').Split('|') | ForEach-Object { $_.Trim() }
    if ($cells.Count -lt 5) { continue }
    $row = [pscustomobject]@{ Item = $cells[0]; Pt = $cells[3] }
    if ($cells[4] -match 'voc') { $his.Add($row) } else { $mine.Add($row) }
}

# ---- speed.csv ----
$csv = Join-Path $root "local\progress\speed.csv"
# Rows of one day keep the file's order (a later row is a later measurement).
$n = 0
$runs = @(if (Test-Path -LiteralPath $csv) { Import-Csv -LiteralPath $csv | Where-Object { $_.fps -match '^\d' } |
          ForEach-Object { $_ | Add-Member order ($n++) -PassThru } })
$names = @{ city = "Cidade"; market = "Mercado à noite"; fire = "Incêndio"; tunnel = "Túnel com luta"; roof = "Telhado"; dock = "Cais"; turn = "Cidade (girando)" }
$colors = @{ city = "#4FA3FF"; market = "#E0452B"; fire = "#F2B134"; tunnel = "#7BD389"; roof = "#B48CFF"; dock = "#9AA0A6"; turn = "#59C3C3" }
$subjects = @{}
function Change-Of($r) {
    if ($r.change -and $r.source -ne 'speed.ps1') { return $r.change }
    if (-not $r.commit) { return "" }
    if (-not $subjects.ContainsKey($r.commit)) { $subjects[$r.commit] = "$(git -C $root log -1 --format=%s $r.commit 2>$null)" }
    $subjects[$r.commit]
}
$dates = @($runs | ForEach-Object { $_.date.Substring(0, 10) } | Sort-Object -Unique)
$w = 760; $h = 300; $left = 44; $bottom = 26; $top = 12
$most = [Math]::Max(150, (($runs | ForEach-Object { [double]$_.fps } | Measure-Object -Maximum).Maximum))
function X([string]$d) { if ($dates.Count -le 1) { return $left } ; $left + ([array]::IndexOf($dates, $d)) * ($w - $left - 12) / ($dates.Count - 1) }
function Y([double]$fps) { $top + ($h - $top - $bottom) * (1 - $fps / $most) }
$svg = [Text.StringBuilder]::new()
[void]$svg.Append("<svg viewBox='0 0 $w $h' role='img' aria-label='FPS por cena'>")
foreach ($f in 0, 30, 60, 90, 120, 144) {
    $y = Y $f
    [void]$svg.Append("<line x1='$left' x2='$($w - 8)' y1='$y' y2='$y' class='grid$(if ($f -eq 144) { ' goal' })'/><text x='$($left - 6)' y='$($y + 4)' class='ax'>$f</text>")
}
[void]$svg.Append("<text x='$($w - 10)' y='$((Y 144) - 4)' class='ax goaltxt'>meta 144</text>")
$jumps = [Collections.Generic.List[object]]::new()
# One line per scene AND settings (the judge, 10/12/2026: a change of settings is not progress); imported
# points are hollow and never joined to measured ones (their settings text differs, so they are other lines).
foreach ($g in ($runs | Group-Object scene, settings)) {
    $scene = $g.Group[0].scene
    $color = if ($colors[$scene]) { $colors[$scene] } else { "#CCCCCC" }
    $imported = $g.Group[0].source -eq 'imported'
    $pts = @($g.Group | Sort-Object date, order)
    $path = ($pts | ForEach-Object { "{0:F1},{1:F1}" -f (X $_.date.Substring(0, 10)), (Y ([double]$_.fps)) }) -join ' '
    if ($pts.Count -gt 1) { [void]$svg.Append("<polyline points='$path' fill='none' stroke='$color' stroke-width='2'$(if ($imported) { " stroke-dasharray='4 3' stroke-opacity='0.6'" })/>") }
    foreach ($p in $pts) { [void]$svg.Append("<circle cx='$("{0:F1}" -f (X $p.date.Substring(0, 10)))' cy='$("{0:F1}" -f (Y ([double]$p.fps)))' r='3' $(if ($imported) { "fill='none' stroke='$color'" } else { "fill='$color'" })><title>$(Esc "$($names[$scene]) $($p.date): $($p.fps) FPS ($($p.settings))")</title></circle>") }
    for ($i = 1; $i -lt $pts.Count; $i++) {
        $a = [double]$pts[$i - 1].fps; $b = [double]$pts[$i].fps
        if ($b -ge $a * 1.05) { $jumps.Add([pscustomobject]@{ Date = $pts[$i].date.Substring(0, 10); Scene = $scene; From = $a; To = $b; Why = (Change-Of $pts[$i]); Settings = $pts[$i].settings }) }
    }
}
[void]$svg.Append("</svg>")
$latest = @($runs | Group-Object scene | ForEach-Object { $_.Group | Sort-Object date, order | Select-Object -Last 1 })


# ---- the page ----
$html = [Text.StringBuilder]::new()
[void]$html.Append(@"
<!doctype html><html lang="pt-BR"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Second Son - painel</title><style>
:root{color-scheme:dark}body{margin:0;background:#0E0F12;color:#ECEDEF;font:15px/1.5 "Segoe UI",system-ui,sans-serif}
main{max-width:860px;margin:0 auto;padding:20px 16px 40px}h1{font-size:22px;margin:0 0 4px}h2{font-size:17px;margin:28px 0 8px;color:#fff}
.sub{color:#9AA0A6;font-size:13px}.card{background:#191C22;border-radius:10px;padding:12px 16px;margin:8px 0}
ul{margin:0;padding-left:20px}li{margin:6px 0}li b{color:#fff}.k{display:flex;flex-wrap:wrap;gap:10px}
.k div{background:#191C22;border-radius:10px;padding:10px 14px;min-width:120px}.k .n{font-size:22px;font-weight:600}
svg{width:100%;height:auto}.grid{stroke:#2A2E36}.goal{stroke:#E0452B;stroke-dasharray:4 4}.ax{fill:#9AA0A6;font-size:11px;text-anchor:end}
.goaltxt{fill:#E0452B}table{border-collapse:collapse;width:100%;font-size:13px}td,th{padding:5px 8px;border-bottom:1px solid #2A2E36;text-align:left;vertical-align:top}
.dot{display:inline-block;width:10px;height:10px;border-radius:50%;margin-right:6px}</style></head><body><main>
<h1>Second Son - painel</h1><div class="sub">Feito sozinho em $(Get-Date -Format 'dd/MM/yyyy HH:mm') a partir do "Open now" do projeto e das medições de velocidade. Ninguém escreve esta página à mão.</div>
<h2>Para você testar ou decidir</h2><div class="card"><ul>
"@)
foreach ($r in $his) { [void]$html.Append("<li>$(Esc $r.Pt)</li>") }
if ($his.Count -eq 0) { [void]$html.Append("<li>Nada agora.</li>") }
[void]$html.Append("</ul></div>")
$proofs = Join-Path (Split-Path $Out) "proofs"
$kept = @(Get-ChildItem -LiteralPath $proofs -Directory -ErrorAction SilentlyContinue | Where-Object { Test-Path (Join-Path $_.FullName "before-after.png") } | Sort-Object LastWriteTime -Descending)
if ($kept.Count -gt 0) {
    [void]$html.Append("<h2>Provas de antes e depois</h2>")
    foreach ($p in $kept) {
        $lines = @(Get-Content -LiteralPath (Join-Path $p.FullName "caption.txt") -Encoding utf8 -ErrorAction SilentlyContinue)
        $title = if ($lines.Count -gt 0) { $lines[0] } else { $p.Name }
        [void]$html.Append("<div class='card'><b>$(Esc $title)</b>")
        foreach ($l in ($lines | Select-Object -Skip 1)) { if ($l.Trim()) { [void]$html.Append("<div class='sub'>$(Esc $l)</div>") } }
        [void]$html.Append("<a href='proofs/$($p.Name)/before-after.png'><img src='proofs/$($p.Name)/before-after.png' style='width:100%;margin-top:8px;border-radius:6px'></a>")
        if (Test-Path (Join-Path $p.FullName "video.mp4")) { [void]$html.Append("<div class='sub'><a style='color:#ECEDEF' href='proofs/$($p.Name)/video.mp4'>Vídeo</a></div>") }
        [void]$html.Append("</div>")
    }
}
[void]$html.Append("<h2>Problemas abertos (comigo)</h2><div class='card'><ul>")
foreach ($r in $mine) { [void]$html.Append("<li>$(Esc $r.Pt)</li>") }
[void]$html.Append("</ul></div><h2>Velocidade (FPS, sem limite de quadros)</h2><div class='k'>")
foreach ($l in $latest) { [void]$html.Append("<div><span class='dot' style='background:$($colors[$l.scene])'></span>$(Esc $names[$l.scene])<div class='n'>$($l.fps) FPS</div><div class='sub'>$(Esc $l.date.Substring(0, 10))</div></div>") }
[void]$html.Append("</div><div class='card'>$($svg.ToString())</div><h2>O que fez a velocidade subir</h2><div class='card'><table><tr><th>Dia</th><th>Cena</th><th>FPS</th><th>Mudança</th><th>Ajustes</th></tr>")
foreach ($j in ($jumps | Sort-Object Date -Descending)) {
    [void]$html.Append("<tr><td>$(Esc $j.Date)</td><td>$(Esc $names[$j.Scene])</td><td>$($j.From) → $($j.To)</td><td>$(Esc $j.Why)</td><td>$(Esc $j.Settings)</td></tr>")
}
[void]$html.Append("</table></div><div class='sub'>As medições vêm de local\progress\speed.csv; cada linha do gráfico é uma cena com os mesmos ajustes; os pontos vazados e tracejados são os importados das anotações antigas (antes de 10/12).</div></main></body></html>")
[IO.File]::WriteAllText($Out, $html.ToString(), [Text.UTF8Encoding]::new($false))
"owner page: $Out ($($his.Count) for you, $($mine.Count) open, $($runs.Count) speed rows)"
