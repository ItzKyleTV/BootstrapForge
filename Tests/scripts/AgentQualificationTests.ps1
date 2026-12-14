param([Parameter(Mandatory=$true)][string]$Graph,[Parameter(Mandatory=$true)][string]$Cli,[Parameter(Mandatory=$true)][string]$Benchmark,[Parameter(Mandatory=$true)][string]$Base,[Parameter(Mandatory=$true)][string]$Alternate)
# Reuse actual benchmark, task and process observations in the qualified fixture.
. "$PSScriptRoot/AgentTaskObservationTests.ps1" -Graph $Graph -Cli $Cli -Benchmark $Benchmark -Base $Base -Alternate $Alternate
$ErrorActionPreference='Stop'
function FileSelection($p,$role,$expected=$null){[ordered]@{path=$p;role=$role;expectBlake3=$expected}}
function ObservationSelection($sel,$status){
    $o=Observe $sel start 0 summary
    [ordered]@{selection=[ordered]@{path=$sel.path;blake3=$sel.hash};terminalBlake3=$o.data.terminal.receiptBlake3;expectedStatus=$status}
}
function Qualify($label,$selection,$mode='full',$expected=0,$reason=''){
    $p="state/qualification-$label-selection.json";Save $p $selection
    $hash=Digest $root $p
    $raw=[string](& $Graph --prepare-qualification --workspace $root --manifest $p --expect-manifest $hash --mode $mode)
    $rc=$LASTEXITCODE;$o=$raw|ConvertFrom-Json;WriteText "state/qualification-$label-result.json" $raw
    Assert ($rc -eq $expected) "qualification $label expected=$expected rc=$rc $raw"
    if($reason){Assert ($o.reason -eq $reason) "qualification $label reason=$($o.reason) expected=$reason"}
    if($rc -eq 0){
        Assert ($o.status -eq 'evidence_matched' -and !$o.fullQualificationEstablished -and !$o.executionAuthenticated -and !$o.approvalAuthority -and !$o.workspaceChanged -and $o.freshEndpointChecks -eq 2) 'qualification flags'
        if($mode -eq 'full'){
            WriteText "state/qualification-$label-receipt.json" $o.receiptBytes
            Assert ((Digest $root "state/qualification-$label-receipt.json") -eq $o.receiptBlake3 -and $enc.GetByteCount($o.receiptBytes) -eq $o.receiptByteCount) 'exact qualification receipt'
        }else{Assert ($null -eq $o.receiptBytes) 'summary included receipt'}
    }
    [pscustomobject]@{data=$o;bytes=$enc.GetByteCount($raw)}
}
# A full stage and summary stage in one real retained task.
$summaryStage=Stage summary verify_reference (Ref state/source.txt) matched
$summaryStage.resultMode='summary'
$mixed=Selection mixed (Task mixed @($verify,$summaryStage))
$r=Execute $mixed 0
$obs1=ObservationSelection $long completed
$obs2=ObservationSelection $mixed completed
$files=@()
for($i=0;$i -lt 16;$i++){
    $p="state/qualification-artifact-$i.bin";[IO.File]::WriteAllBytes("$root/$p",[byte[]]@(0,$i,255,10,13))
    $files+=@(FileSelection $p artifact)
}
$files+=@(FileSelection state/source.txt source (Digest $root state/source.txt))
$selection=[ordered]@{format='agent-qualification-selection-v1';workspace=$workspace;task='fixture-qualification';prior=$null;files=$files;observations=@($obs1,$obs2)}
$first=Qualify first $selection
$firstReceipt=$first.data.receiptBytes|ConvertFrom-Json
Assert ($first.data.counts.added -eq 17 -and $first.data.counts.files -eq 17 -and $first.data.counts.observations -eq 2 -and $firstReceipt.observations[0].fullStageReceiptsVerified -eq 2 -and $firstReceipt.observations[1].fullStageReceiptsVerified -eq 1 -and $firstReceipt.observations[1].summaryStageReceiptsUnverified -eq 1) 'initial qualification'
foreach($row in $firstReceipt.files){Assert ($row.blake3 -eq (Digest $root $row.path) -and $row.bytes -eq (Get-Item "$root/$($row.path)").Length) 'file fingerprint oracle'}
# Same exact selection, full versus compact result must bind identical receipt.
$summary=Qualify first-summary $selection summary
Assert ($summary.data.receiptBlake3 -eq $first.data.receiptBlake3) 'summary receipt digest'
$selection.prior=Ref state/qualification-first-receipt.json
$unchanged=Qualify unchanged $selection
$unchangedSummary=Qualify unchanged-summary $selection summary
Assert ($unchanged.data.counts.unchanged -eq 17 -and $unchanged.data.changes.Count -eq 0 -and $unchanged.data.receiptBlake3 -eq $unchangedSummary.data.receiptBlake3 -and $unchangedSummary.bytes -lt $unchanged.bytes) 'unchanged incremental selection'
# A retained path with null expected digest may not silently adopt new bytes.
$p='state/qualification-artifact-0.bin'
$oldBytes=[IO.File]::ReadAllBytes("$root/$p")
[IO.File]::WriteAllBytes("$root/$p",[byte[]]@(0,0,255,11,13))
$r=Qualify stale-retained $selection full 2 qualification_retained_changed
$selection.files[0].expectBlake3=$firstReceipt.files[0].blake3
$r=Qualify stale-explicit $selection full 2 qualification_file_changed
$selection.files[0].expectBlake3=Digest $root $p
WriteText state/new-evidence.txt 'new selected evidence'
$selection.files=@($selection.files|Where-Object path -ne 'state/qualification-artifact-1.bin')+@(FileSelection state/new-evidence.txt evidence)
$changed=Qualify changed $selection
$changedSummary=Qualify changed-summary $selection summary
Assert ($changed.data.counts.replaced -eq 1 -and $changed.data.counts.unchanged -eq 15 -and $changed.data.counts.added -eq 1 -and $changed.data.counts.omitted -eq 1 -and $changed.data.omitted[0].path -eq 'state/qualification-artifact-1.bin' -and (Test-Path "$root/state/qualification-artifact-1.bin") -and $changed.data.receiptBlake3 -eq $changedSummary.data.receiptBlake3) 'incremental change accounting'
# Negative cases preserve previous evidence; never infer test success from role labels.
$stable=$selection.files
$selection.files=@($stable)+@(FileSelection 'STATE/qualification-artifact-0.bin' artifact)
$r=Qualify duplicate $selection full 2 qualification_file_selector
$selection.files=$stable
$selection.files[0].role='source'
$r=Qualify changed-role $selection full 2 qualification_prior_identity
$selection.files[0].role='artifact'
$selection.files=@($stable)+@(FileSelection '.bootstrapforge/journals/forbidden.bfjournal' evidence)
$r=Qualify protected $selection full 2 qualification_file_selector
$selection.files=@($stable)+@(FileSelection 'state/observe-long.json' evidence)
$r=Qualify alias $selection full 2 qualification_file_selector
$selection.files=$stable
$priorRef=$selection.prior;$selection.prior=[ordered]@{path=$priorRef.path;blake3=('1'*64)}
$r=Qualify stale-prior $selection full 2 coordination_reference_changed
$selection.prior=$priorRef
$badObs=ObservationSelection $failed stopped
$selection.observations=@($badObs)
$stopped=Qualify stopped $selection
$stoppedReceipt=$stopped.data.receiptBytes|ConvertFrom-Json
Assert ($stoppedReceipt.observations[0].status -eq 'stopped' -and !$stoppedReceipt.fullQualificationEstablished) 'stopped evidence mislabeled'
$badObs.expectedStatus='completed'
$r=Qualify wrong-terminal-status $selection full 2 qualification_terminal_binding
$badObs.expectedStatus='stopped';$badObs.terminalBlake3='1'*64
$r=Qualify wrong-terminal-hash $selection full 2 qualification_terminal_binding
$selection.observations=@([ordered]@{selection=[ordered]@{path=$stale.path;blake3=$stale.hash};terminalBlake3=('1'*64);expectedStatus='completed'})
$r=Qualify incomplete $selection full 2 qualification_terminal_binding
$selection.observations=@($obs1,$obs2)
$taskRef=(Get-Content "$root/$($long.path)" -Raw|ConvertFrom-Json).task
$taskBytes=[IO.File]::ReadAllText("$root/$($taskRef.path)")
WriteText $taskRef.path ($taskBytes+' ')
$r=Qualify stale-task $selection full 2 coordination_reference_changed
WriteText $taskRef.path $taskBytes
$logBytes=[IO.File]::ReadAllText("$root/$($long.log)")
WriteText $long.log ($logBytes+'x')
$r=Qualify corrupt-log $selection full 2 observation_terminal_tail
WriteText $long.log $logBytes
# Refuse a prior receipt from a different task, even with exact pinned bytes.
$selection.task='other-task'
$r=Qualify wrong-prior-task $selection full 2 qualification_prior_binding
$selection.task='fixture-qualification'
$selection.files=@($stable)+@(FileSelection 'state/missing-artifact.bin' artifact)
$r=Qualify missing $selection full 2 evidence_unavailable
$selection.files=$stable
# Explicit bounds and duplicate observed selection.
$selection.observations=@($obs1,$obs1)
$r=Qualify duplicate-observation $selection full 2 qualification_alias
$selection.observations=@($obs1,$obs2)
$selection.files=@(for($i=0;$i -lt 65;$i++){FileSelection "state/extra-$i.txt" evidence})
$r=Qualify file-count-bound $selection full 2 qualification_selection_bound
$selection.files=@($stable)+@(FileSelection 'state/oversized.bin' artifact)
[IO.File]::WriteAllBytes("$root/state/oversized.bin",[byte[]]::new(1048577))
$r=Qualify oversized $selection full 2 evidence_unavailable
$selection.files=$stable
$verified=Qualify restored $selection summary
Assert ($verified.data.observations.Count -eq 2 -and $verified.data.observations[1].summaryStageReceiptsUnverified -eq 1 -and !$verified.data.observations[1].PSObject.Properties['stageEvidence']) 'compact observation metadata'
Assert ($verified.data.receiptBlake3 -eq $changed.data.receiptBlake3) 'restored deterministic receipt'
Save state/qualification-native-analysis.json ([ordered]@{format='wa10a-qualification-fixture-v1';workspace=$workspace;files=17;freshHashOracleCount=17;fullReceipts=4;refusals=17;initialFullBytes=$first.bytes;initialSummaryBytes=$summary.bytes;unchangedFullBytes=$unchanged.bytes;unchangedSummaryBytes=$unchangedSummary.bytes;changedFullBytes=$changed.bytes;changedSummaryBytes=$changedSummary.bytes;observations=2;fullStageReceiptsVerified=3;summaryStageReceiptsUnverified=1;stoppedEvidenceRetained=$true;sourceEditedByQualifier=$false;fullQualificationEstablished=$false})
'WA10a exact native qualification receipts, delta summary and stale refusal passed'

. "$PSScriptRoot/AgentQualificationPackageFixture.ps1"

. "$PSScriptRoot/WorkflowProfileFixture.ps1"
