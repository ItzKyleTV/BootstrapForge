param([string]$Graph,[string]$Cli,[string]$Root)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false)
"fixture=$($Root.Replace('\','/'))"
function Assert($c,$m){if(!$c){throw $m}}
function Raw($p,$v){[IO.File]::WriteAllText("$Root/$p",[string]$v,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 30 -Compress)}
function Digest($p){$r=& $Cli stat --workspace $Root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $r.file.blake3) "hash $p";$r.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
$execution=Get-Content "$Root/state/packet-execution.json" -Raw|ConvertFrom-Json
$artA=Digest build/Release/A.exe;$artB=Digest build/Release/B.exe
function Arm($name,$parallel){
    $execution.parallel=$parallel
    $p="state/schedule-$name-execution.json";Save $p $execution;$h=Digest $p
    $raw=[string](& $Graph --execute-coordinated-build --workspace $Root --manifest $p --expect-manifest $h --authorize-execution $h)
    $rc=$LASTEXITCODE;Raw "state/schedule-$name-receipt.json" $raw;$r=$raw|ConvertFrom-Json
    Assert ($rc -eq 0 -and $r.status -eq 'default_build_and_tests_passed' -and $r.completionEvidenceReady -and $r.ordinaryPassRowsVerified -and $r.registeredTests -eq 2 -and (Digest build/Release/A.exe) -eq $artA -and (Digest build/Release/B.exe) -eq $artB) "actual same-input execution $name"
    $cp="state/schedule-$name-completion.json"
    Save $cp ([ordered]@{format='coordinated-build-completion-v1';execution=(Ref $p);receipt=(Ref "state/schedule-$name-receipt.json");nextBaseline="state/schedule-$name-next-baseline.json";nextCoordination="state/schedule-$name-next-coordination.json"})
    Ref $cp
}
$pairs=@()
for($i=0;$i -lt 3;$i++){
    if($i%2 -eq 0){$a=Arm "$i-baseline" 1;$b=Arm "$i-candidate" 2;$first='baseline'}
    else{$b=Arm "$i-candidate" 2;$a=Arm "$i-baseline" 1;$first='candidate'}
    $pairs+=@([ordered]@{id="pair-$i";first=$first;baseline=$a;candidate=$b})
}
$m=[ordered]@{format='adaptive-schedule-selection-v1';workspace=$Root.Replace('\','/').ToLowerInvariant();configuration='Release';workload='retained_same_input_builds';candidateParallel=2;resources=[ordered]@{maximumParallel=2;reservedLogicalProcessors=0;reservedMemoryMiB=0;memoryMiBPerSlot=64};pairs=$pairs}
function Advise($name,$code=0,$reason=''){
    $p="state/schedule-$name-selection.json";Save $p $m;$h=Digest $p
    $raw=[string](& $Graph --advise-schedule --workspace $Root --manifest $p --expect-manifest $h)
    $rc=$LASTEXITCODE;Raw "state/schedule-$name-result.json" $raw;$r=$raw|ConvertFrom-Json
    Assert ($rc -eq $code) "advise $name rc=$rc expected=$code $raw"
    if($reason){Assert ($r.reason -eq $reason) "advise $name reason=$($r.reason) expected=$reason"}
    if(!$code){
        Assert ($r.status -eq 'advisory_schedule' -and $r.testParallel -eq 1 -and $r.allRegisteredTests -and $r.defaultBuild -and $r.registeredTests.Count -eq 2 -and $r.runSerialTests -contains 'ATest' -and !$r.approvalAuthority -and !$r.automaticDispatch -and !$r.workspaceChanged -and $r.requiresFullQualification -and !$r.startBuildStateControlled -and !$r.historicalExecutionAuthenticated) 'schedule scope'
        if($r.proposedExecution){
            Raw "state/schedule-$name-proposed.json" $r.proposedExecution.content
            Assert ((Digest "state/schedule-$name-proposed.json") -eq $r.proposedExecution.blake3 -and $enc.GetByteCount($r.proposedExecution.content) -eq $r.proposedExecution.bytes) 'exact proposed execution'
            $p=$r.proposedExecution.content|ConvertFrom-Json
            Assert ($p.parallel -eq $r.recommendedBuildParallel -and $p.mode -eq 'default_build_all_tests') 'execution disposition'
            $p.parallel=$execution.parallel
            Assert (($p|ConvertTo-Json -Depth 20 -Compress) -ceq ($execution|ConvertTo-Json -Depth 20 -Compress)) 'only parallel differs'
        }
    }
    $r
}
$r=Advise measured
function Median($v){$a=@($v|Sort-Object);$a[1]}
$bb=@();$cb=@();$bt=@();$ct=@();$wins=0
foreach($pair in $r.pairs){
    foreach($arm in @('baseline','candidate')){
        $s=$pair.$arm;$x=Get-Content "$Root/$($s.receipt.path)" -Raw|ConvertFrom-Json
        $sum=0;foreach($stage in $x.stages){$sum+=$stage.execution.wallMilliseconds}
        Assert ($s.buildMilliseconds -eq $x.stages[1].execution.wallMilliseconds -and $s.testMilliseconds -eq $x.stages[3].execution.wallMilliseconds -and [Math]::Abs($s.stageMillisecondsSum-$sum) -lt 0.000001) 'native timing oracle'
    }
    $bb+=$pair.baseline.buildMilliseconds;$cb+=$pair.candidate.buildMilliseconds
    $bt+=$pair.baseline.stageMillisecondsSum;$ct+=$pair.candidate.stageMillisecondsSum
    if($pair.candidate.buildMilliseconds -lt $pair.baseline.buildMilliseconds){$wins++}
}
$improvement=100*((Median $bb)-(Median $cb))/(Median $bb)
$gate=$improvement -ge 15 -and $wins -eq 3 -and (Median $ct) -le (Median $bt)*1.05
Assert ([Math]::Abs($r.measurements.buildImprovementPercent-$improvement) -lt 0.000001 -and $r.measurements.candidateBuildWins -eq $wins -and $r.measurements.measurementGatePassed -eq $gate) 'gate oracle'
$expected=if($r.resources.allowedParallel -eq 0){$null}elseif($gate -and $r.resources.allowedParallel -ge 2){2}else{1}
Assert ($r.recommendedBuildParallel -eq $expected) 'resource gate oracle'
$m.resources.maximumParallel=1;$c=Advise capped
Assert ($c.resources.allowedParallel -le 1 -and $c.recommendedBuildParallel -ne 2) 'cap respected'
$m.resources.maximumParallel=2;$m.resources.reservedLogicalProcessors=256
$c=Advise exhausted;Assert ($c.resources.allowedParallel -eq 0 -and $null -eq $c.recommendedBuildParallel -and $null -eq $c.proposedExecution) 'exhausted budget refuses recommendation'
$m.resources.reservedLogicalProcessors=0
$m.configuration='Debug';$x=Advise wrong-config 2 schedule_context_mismatch;$m.configuration='Release'
$m.candidateParallel=3;$x=Advise wrong-parallel 2 schedule_parallel_binding;$m.candidateParallel=2
$m.pairs[0].first='candidate';$x=Advise order 2 schedule_pair_order;$m.pairs[0].first='baseline'
$orig=$m.pairs[1].baseline;$m.pairs[1].baseline=$m.pairs[0].baseline;$x=Advise alias 2 schedule_alias;$m.pairs[1].baseline=$orig
# Different completion path, same exact receipt must not inflate sample size.
$cp=Get-Content "$Root/$($m.pairs[0].baseline.path)" -Raw|ConvertFrom-Json
$cp.nextBaseline='state/duplicate-next-baseline.json';$cp.nextCoordination='state/duplicate-next-coordination.json'
Save state/schedule-duplicate-completion.json $cp
$m.pairs[1].baseline=Ref state/schedule-duplicate-completion.json;$x=Advise duplicate-receipt 2 schedule_duplicate_receipt;$m.pairs[1].baseline=$orig
$cp=Get-Content "$Root/$($m.pairs[0].baseline.path)" -Raw|ConvertFrom-Json
$bad=Get-Content "$Root/$($cp.receipt.path)" -Raw|ConvertFrom-Json
$bad.stages[1].execution.combinedLogBlake3='1'*64
Save state/schedule-forged-receipt.json $bad;$cp.receipt=Ref state/schedule-forged-receipt.json
Save state/schedule-forged-completion.json $cp
$orig=$m.pairs[0].baseline;$m.pairs[0].baseline=Ref state/schedule-forged-completion.json;$x=Advise forged 2 completion_stage_evidence;$m.pairs[0].baseline=$orig
$original=[IO.File]::ReadAllBytes("$Root/build/Release/A.exe")
[IO.File]::WriteAllBytes("$Root/build/Release/A.exe",[byte[]]@(0,1,2))
$x=Advise artifact-drift 2 completion_artifacts_changed
[IO.File]::WriteAllBytes("$Root/build/Release/A.exe",$original)
Assert ((Digest build/Release/A.exe) -eq $artA -and (Digest build/Release/B.exe) -eq $artB -and @(Get-ChildItem "$Root/state" -Filter 'schedule-*-next-*.json').Count -eq 0) 'artifacts restored and no publication'
Save state/schedule-analysis.json ([ordered]@{format='wa15-fixture-v1';nativeExecutions=6;pairs=3;refusals=7;resourceScenarios=3;runSerialPreserved=$true;exactTimingOracle=$true;measurementGate=$gate;recommended=$r.recommendedBuildParallel;baselineMedianMs=$r.measurements.baselineBuildMedianMs;candidateMedianMs=$r.measurements.candidateBuildMedianMs;buildImprovementPercent=$improvement;actualPeakMemoryMeasured=$false})
'WA15 actual paired native execution, scheduling gate and resource caps passed'
