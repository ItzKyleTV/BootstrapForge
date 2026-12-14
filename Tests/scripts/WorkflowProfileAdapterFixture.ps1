param([string]$Graph,[string]$Cli,[string]$Root,[string]$Operation,[string]$InputPath,[string]$ExpectedArtifact)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false)
function Assert($c,$m){if(!$c){throw $m}}
function Digest($p){$r=& $Cli stat --workspace $Root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $r.file.blake3) "hash $p";$r.file.blake3}
$p="state/profile-$Operation-selection.json"
$m=[ordered]@{format='workflow-profile-selection-v1';workspace=$Root.Replace('\','/').ToLowerInvariant();pairs=1;operations=@([ordered]@{id='adapter';operation=$Operation;input=[ordered]@{path=$InputPath;blake3=(Digest $InputPath)};expectedArtifactBlake3=$ExpectedArtifact})}
[IO.File]::WriteAllText("$Root/$p",($m|ConvertTo-Json -Depth 12 -Compress),$enc)
$raw=[string](& $Graph --profile-workflow --workspace $Root --manifest $p --expect-manifest (Digest $p))
$rc=$LASTEXITCODE;[IO.File]::WriteAllText("$Root/state/profile-$Operation-result.json",$raw,$enc)
Assert ($rc -eq 0) "adapter $Operation $raw"
$r=$raw|ConvertFrom-Json;$a=$r.operations[0].samples[0]
Assert ($r.status -eq 'profiled' -and $r.pairedComparisons -eq 1 -and $r.operations[0].artifactBlake3 -eq $ExpectedArtifact -and $a.equivalent -and $a.full.responseBytes -gt $a.summary.responseBytes -and $a.full.observations.reader.calls -gt 0 -and $a.summary.observations.reader.calls -gt 0 -and $null -eq $r.connectorNanoseconds) 'adapter scope/equivalence'
"WA16 $Operation adapter exact profile passed"
