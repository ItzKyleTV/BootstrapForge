# WA16 paired profiler fixture; use the actual retained task observations and qualification.
function ProfileRun($name,$m,$code=0,$reason=''){
    $p="state/profile-$name-selection.json";Save $p $m;$h=Digest $root $p
    $raw=[string](& $Graph --profile-workflow --workspace $root --manifest $p --expect-manifest $h)
    $rc=$LASTEXITCODE;WriteText "state/profile-$name-result.json" $raw;$r=$raw|ConvertFrom-Json
    Assert ($rc -eq $code) "profile $name rc=$rc expected=$code $raw"
    if($reason){Assert ($r.reason -eq $reason) "profile $name reason=$($r.reason) expected=$reason"}
    $r
}
$ops=@([ordered]@{id='qualification';operation='qualification';input=(Ref state/qualification-changed-selection.json);expectedArtifactBlake3=$changed.data.receiptBlake3},[ordered]@{id='observe';operation='terminal_observation';input=$obs1.selection;expectedArtifactBlake3=$obs1.terminalBlake3})
$sel=[ordered]@{format='workflow-profile-selection-v1';workspace=$workspace;pairs=3;operations=$ops}
$result=ProfileRun paired $sel
Assert ($result.status -eq 'profiled' -and $result.pairedComparisons -eq 6 -and $result.nativeOperationsMeasured -eq 12 -and $result.profileCommandInvocations -eq 1 -and $null -eq $result.connectorNanoseconds -and $null -eq $result.connectorRequestsMeasured -and !$result.kernelIoMeasured -and !$result.workspaceChanged -and !$result.approvalAuthority) 'profile scope'
$directFull=[IO.File]::ReadAllText("$root/state/qualification-changed-result.json")
$directSummary=[IO.File]::ReadAllText("$root/state/qualification-changed-summary-result.json")
$history=$result.operations[1].retainedTask
Assert ($history.terminal.receiptBlake3 -eq $obs1.terminalBlake3 -and $history.fullStageReceiptsVerified -eq 2 -and $history.processCount -gt 0 -and $history.historicalNotCurrentTiming -and !$history.executionAuthenticated) 'retained task timing'
$terminal=Get-Content "$root/state/long-terminal.json" -Raw|ConvertFrom-Json
for($i=0;$i -lt $terminal.stageReceipts.Count;$i++){Assert ($history.stages[$i].wallMilliseconds -eq $terminal.stageReceipts[$i].wallMilliseconds -and $history.stages[$i].id -eq $terminal.stageReceipts[$i].id) 'historical duration oracle'}
foreach($op in $result.operations){
    foreach($pair in $op.samples){
        Assert ($pair.equivalent -and $pair.full.responseBytes -gt $pair.summary.responseBytes -and $pair.first -eq $(if($pair.pair%2 -eq 0){'full'}else{'summary'})) 'paired equivalence'
        foreach($arm in @($pair.full,$pair.summary)){
            $o=$arm.observations
            Assert ($arm.nativeNanoseconds -gt 0 -and $o.reader.calls -gt 0 -and $o.blake3.calls -gt 0 -and !$o.pathTrackingLimited -and $o.repeatedPathReads -gt 0) 'instrumented measurements'
            $calls=0;$bytes=0
            foreach($r in $o.repeatedPaths){$calls+=$r.calls-1;$bytes+=$r.repeatedBytes}
            Assert ($calls -eq $o.repeatedPathReads -and $bytes -eq $o.repeatedPathBytes) 'counter arithmetic'
            if($op.operation -eq 'qualification'){
                Assert ($o.observationLog.calls -eq 4) 'two logs read at both endpoints'
                $oracle=0
                foreach($r in ($changed.data.receiptBytes|ConvertFrom-Json).observations){$oracle+=2*$r.logBytes}
                Assert ($o.observationLog.bytes -eq $oracle) 'exact log bytes'
            }else{
                Assert ($o.observationLog.calls -eq 1 -and $o.observationLog.bytes -eq (Get-Item "$root/$($long.log)").Length) 'one terminal read'
            }
        }
        Assert ($pair.full.observations.reader.bytes -eq $pair.summary.observations.reader.bytes -and $pair.full.observations.observationLog.bytes -eq $pair.summary.observations.observationLog.bytes) 'same fresh input bytes'
        if($op.operation -eq 'qualification'){
            Assert ($pair.full.responseBytes -eq $enc.GetByteCount($directFull)+1 -and $pair.summary.responseBytes -eq $enc.GetByteCount($directSummary)+1) 'standalone exact output size'
        }
    }
}
$original=$ops[0].expectedArtifactBlake3;$ops[0].expectedArtifactBlake3='1'*64
$r=ProfileRun wrong-oracle $sel 2 workflow_profile_oracle
$ops[0].expectedArtifactBlake3=$original
$ops[0].operation='run_benchmark';$r=ProfileRun forbidden $sel 2 workflow_profile_operation;$ops[0].operation='qualification'
$sel.pairs=6;$r=ProfileRun pair-bound $sel 2 transaction_bound;$sel.pairs=3
$sel.operations=@($ops[0],$ops[0]);$r=ProfileRun duplicate $sel 2 workflow_profile_identity;$sel.operations=$ops
$old=$ops[1].input;$ops[1].input=[ordered]@{path=$stale.path;blake3=$stale.hash}
$r=ProfileRun incomplete $sel 2 workflow_profile_terminal_required
$ops[1].input=$old
Save state/profile-analysis.json ([ordered]@{format='wa16-fixture-v1';pairs=6;arms=12;refusals=5;historicalStages=$history.stages.Count;historicalProcesses=$history.processCount;exactResponseOracle=$true;exactLogBytesOracle=$true;connectorMeasured=$false})
'WA16 paired native workflow profile, retained stage times and exact byte counters passed'
