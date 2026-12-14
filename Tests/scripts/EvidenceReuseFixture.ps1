param([string]$Graph,[string]$Cli,[string]$Root,[string]$Operation,[string]$InputPath,[string]$ExpectedArtifact,[string]$WatchedPath)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false)
function Assert($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$Root/$p",[string]$s,$enc)}
function Digest($p){$r=& $Cli stat --workspace $Root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $r.file.blake3) "hash $p";$r.file.blake3}
$inputHash=Digest $InputPath;$before=Digest $WatchedPath
$m=[ordered]@{format='evidence-reuse-selection-v1';workspace=$Root.Replace('\','/').ToLowerInvariant();operation=$Operation;input=[ordered]@{path=$InputPath;blake3=$inputHash};expectedArtifactBlake3=$ExpectedArtifact;pairs=5}
$p="state/reuse-$Operation-selection.json";Raw $p ($m|ConvertTo-Json -Depth 12 -Compress)
$h=Digest $p
$raw=[string](& $Graph --compare-evidence-reuse --workspace $Root --manifest $p --expect-manifest $h)
$rc=$LASTEXITCODE;Raw "state/reuse-$Operation-result.json" $raw;Assert ($rc -eq 0) "compare $Operation $raw"
$r=$raw|ConvertFrom-Json
Assert ($r.status -eq 'compared' -and $r.artifactBlake3 -eq $ExpectedArtifact -and $r.pairs.Count -eq 5 -and $r.independentEndpointsRetained -and $r.nativeTaskGuardsRetained -and !$r.workspaceChanged -and !$r.connectorMeasured -and !$r.kernelIoMeasured -and !$r.approvalAuthority) 'comparison scope'
foreach($pair in $r.pairs){
    $a=$pair.baseline;$b=$pair.reuse
    Assert ($pair.equivalent -and $pair.first -eq $(if($pair.pair%2 -eq 0){'baseline'}else{'reuse'}) -and $a.observations.reader.calls -gt $b.observations.reader.calls -and $a.observations.reader.bytes -gt $b.observations.reader.bytes -and $a.observations.blake3.calls -gt $b.observations.blake3.calls -and $a.observations.blake3.bytes -gt $b.observations.blake3.bytes) 'measured savings'
    if($Operation -eq 'source_index'){
        Assert (($a.observations.reader.bytes-$b.observations.reader.bytes) -eq $a.operationMetrics.lexicallyScannedBytes -and $a.observations.reader.calls-$b.observations.reader.calls -eq 14) 'capture byte reuse exact oracle'
    }
}
$command=if($Operation -eq 'source_index'){'--prepare-source-index'}else{'--prepare-work-package'}
function Direct($name,$policy,$expected){
    $raw=[string](& $Graph $command --workspace $Root --manifest $InputPath --expect-manifest $inputHash --mode full --read-policy $policy)
    $rc=$LASTEXITCODE;Raw "state/reuse-$Operation-$name-$policy.json" $raw;$v=$raw|ConvertFrom-Json
    Assert ($rc -eq $expected) "$Operation $name $policy expected=$expected got=$rc $raw"
    if(!$expected){
        $hash=if($Operation -eq 'source_index'){$v.indexBlake3}else{$v.packageBlake3}
        Assert ($hash -eq $ExpectedArtifact) 'direct legacy/reuse fingerprint'
    }else{Assert ($v.reason -eq 'evidence_unavailable') "$Operation $name $policy native refusal"}
}
foreach($policy in @('fresh','reuse')){Direct normal $policy 0}
# The existing native pinned reader must still refuse an active writer handle.
$stream=[IO.File]::Open("$Root/$WatchedPath",[IO.FileMode]::Open,[IO.FileAccess]::Write,[IO.FileShare]::ReadWrite)
try{foreach($policy in @('fresh','reuse')){Direct writer $policy 2}}finally{$stream.Dispose()}
# A second physical name is unsafe even when it has identical bytes.
$link="$Root/state/reuse-$Operation-alias.tmp"
Assert (!(Test-Path $link)) 'fixture alias exists'
New-Item -ItemType HardLink -Path $link -Target "$Root/$WatchedPath"|Out-Null
try{foreach($policy in @('fresh','reuse')){Direct alias $policy 2}}finally{Remove-Item -LiteralPath $link}
Assert ((Digest $WatchedPath) -eq $before -and (Digest $InputPath) -eq $inputHash) 'restored fixture inputs'
function Median($v){$a=@($v|Sort-Object);$a[2]}
$a=$r.pairs[0].baseline.observations;$b=$r.pairs[0].reuse.observations
$analysis=[ordered]@{format='wa18a-reuse-fixture-v1';operation=$Operation;pairs=5;refusals=4;baselineReaderBytes=$a.reader.bytes;reuseReaderBytes=$b.reader.bytes;baselineHashBytes=$a.blake3.bytes;reuseHashBytes=$b.blake3.bytes;baselineReaderCalls=$a.reader.calls;reuseReaderCalls=$b.reader.calls;baselineHashCalls=$a.blake3.calls;reuseHashCalls=$b.blake3.calls;baselineMedianMs=((Median @($r.pairs.baseline.nativeNanoseconds))/1e6);reuseMedianMs=((Median @($r.pairs.reuse.nativeNanoseconds))/1e6);wins=@($r.pairs|Where-Object {$_.reuse.nativeNanoseconds -lt $_.baseline.nativeNanoseconds}).Count;artifactBlake3=$ExpectedArtifact}
Raw "state/reuse-$Operation-analysis.json" ($analysis|ConvertTo-Json -Depth 10 -Compress)
"WA18 $Operation five equivalent pairs, writer and hardlink refusals passed"
