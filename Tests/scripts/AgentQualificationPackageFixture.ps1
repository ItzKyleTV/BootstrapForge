# WA10b: package two disjoint native leaf inventories, with actual benchmark audit.
$benchmarkNative=(Get-Content "$root/state/long-terminal.json" -Raw|ConvertFrom-Json).stageReceipts[1].receiptBytes|ConvertFrom-Json
WriteText state/qualification-benchmark.json $benchmarkNative.nativeReceiptBytes
$benchReport=Ref state/qualification-benchmark.json
$benchmarkAudit=[ordered]@{format='agent-task-benchmark-audit-v1';report=$benchReport;runnerPath=$runner.path;runnerBlake3=$runner.blake3}
Save state/qualification-benchmark-audit.json $benchmarkAudit
$more=@(FileSelection state/qualification-benchmark.json benchmark_report $benchReport.blake3)
for($i=0;$i -lt 63;$i++){
    $p="state/package-artifact-$i.bin";[IO.File]::WriteAllBytes("$root/$p",[byte[]]@(0,$i,255,13,10))
    $more+=@(FileSelection $p artifact)
}
$leaf2=[ordered]@{format='agent-qualification-selection-v1';workspace=$workspace;task='fixture-qualification';prior=$null;files=$more;observations=@()}
$second=Qualify second-leaf $leaf2
Assert ($second.data.counts.files -eq 64) 'second leaf bound'
$firstLeaf=[ordered]@{selection=(Ref state/qualification-changed-selection.json);receipt=(Ref state/qualification-changed-receipt.json)}
$secondLeaf=[ordered]@{selection=(Ref state/qualification-second-leaf-selection.json);receipt=(Ref state/qualification-second-leaf-receipt.json)}
$check=[ordered]@{kind='benchmark_audit';input=(Ref state/qualification-benchmark-audit.json);expectedStatus='validated_no_regression'}
$package=[ordered]@{format='agent-qualification-package-selection-v1';workspace=$workspace;task='fixture-qualification';leaves=@($firstLeaf,$secondLeaf);checks=@($check)}
function Package($label,$selector,$mode='full',$expected=0,$reason=''){
    $p="state/package-$label-selection.json";Save $p $selector;$h=Digest $root $p
    $raw=[string](& $Graph --prepare-qualification-package --workspace $root --manifest $p --expect-manifest $h --mode $mode)
    $rc=$LASTEXITCODE;$o=$raw|ConvertFrom-Json;WriteText "state/package-$label-result.json" $raw
    Assert ($rc -eq $expected) "package $label rc=$rc expected=$expected $raw"
    if($reason){Assert ($o.reason -eq $reason) "package $label reason=$($o.reason) expected=$reason"}
    if($rc -eq 0){
        Assert ($o.status -eq 'evidence_matched' -and $o.freshValidationPasses -eq 2 -and !$o.approvalAuthority -and !$o.executionAuthenticated -and !$o.fullQualificationEstablished -and !$o.workspaceChanged) 'package flags'
        if($mode -eq 'full'){
            WriteText "state/package-$label-receipt.json" $o.receiptBytes
            Assert ((Digest $root "state/package-$label-receipt.json") -eq $o.receiptBlake3 -and $enc.GetByteCount($o.receiptBytes) -eq $o.receiptByteCount) 'exact package receipt'
        }else{Assert ($null -eq $o.receiptBytes) 'package summary leaked receipt'}
    }
    [pscustomobject]@{data=$o;bytes=$enc.GetByteCount($raw)}
}
$combined=Package combined $package
$compact=Package compact $package summary
$combinedReceipt=$combined.data.receiptBytes|ConvertFrom-Json
Assert ($combined.data.counts.files -eq 81 -and $combined.data.counts.leaves -eq 2 -and $combined.data.counts.observations -eq 2 -and $combined.data.counts.fullStageReceiptsVerified -eq 3 -and $combined.data.counts.summaryStageReceiptsUnverified -eq 1 -and $combined.data.receiptBlake3 -eq $compact.data.receiptBlake3 -and $compact.bytes -lt $combined.bytes) 'package aggregate and compact identity'
Assert ($combinedReceipt.checks[0].nativeResult.status -eq 'validated' -and $combinedReceipt.checks[0].nativeResult.report.blake3 -eq $benchReport.blake3 -and !$combinedReceipt.checks[0].nativeResult.environmentVerified) 'native audit'
$direct=[string](& $Benchmark --inspect-report state/qualification-benchmark.json --workspace $root)
Assert ($LASTEXITCODE -eq 0) 'direct native audit'
WriteText state/package-native-audit.json $direct
Assert ((Digest $root state/package-native-audit.json) -eq $combinedReceipt.checks[0].nativeResultBlake3) 'direct audit equivalence'
# Byte changes in a retained leaf, even where its original selection allowed fresh hashes.
$p='state/package-artifact-1.bin';$bytes=[IO.File]::ReadAllBytes("$root/$p")
[IO.File]::WriteAllBytes("$root/$p",[byte[]]@(1,2,3))
$r=Package stale-leaf $package full 2 qualification_package_leaf_changed
[IO.File]::WriteAllBytes("$root/$p",$bytes)
$package.leaves=@($firstLeaf,$firstLeaf)
$r=Package duplicate-leaf $package full 2 qualification_package_alias
$package.leaves=@($firstLeaf,$secondLeaf)
$package.task='other-task'
$r=Package wrong-task $package full 2 qualification_package_task_mismatch
$package.task='fixture-qualification'
$check.expectedStatus='validated_regression'
$r=Package regression-gate $package full 2 qualification_semantic_regression
$check.expectedStatus='validated_no_regression'
# Rehash a corrupt report AND its audit selector, independent of inventoried file.
$badReport=[IO.File]::ReadAllText("$root/state/qualification-benchmark.json")|ConvertFrom-Json
$badReport.exitCode=7
Save state/package-invalid-benchmark.json $badReport
$badAudit=[ordered]@{format='agent-task-benchmark-audit-v1';report=(Ref state/package-invalid-benchmark.json);runnerPath=$runner.path;runnerBlake3=$runner.blake3}
Save state/package-invalid-audit.json $badAudit
$originalInput=$check.input;$check.input=Ref state/package-invalid-audit.json
$r=Package forged-benchmark $package full 2 task_benchmark_audit
$check.input=$originalInput
# Distinct leaf selectors do not allow duplicated artifact counting.
$duplicateLeaf=[ordered]@{format='agent-qualification-selection-v1';workspace=$workspace;task='fixture-qualification';prior=$null;files=@(FileSelection state/package-artifact-1.bin artifact);observations=@()}
$r=Qualify overlapping-leaf $duplicateLeaf
$overlap=[ordered]@{selection=(Ref state/qualification-overlapping-leaf-selection.json);receipt=(Ref state/qualification-overlapping-leaf-receipt.json)}
$package.leaves=@($firstLeaf,$secondLeaf,$overlap)
$r=Package overlap $package full 2 qualification_package_duplicate_artifact
$package.leaves=@($firstLeaf,$secondLeaf)
$badReceipt=$second.data.receiptBytes|ConvertFrom-Json
$badReceipt.files[0].bytes=0
Save state/package-forged-leaf-receipt.json $badReceipt
$package.leaves=@($firstLeaf,[ordered]@{selection=$secondLeaf.selection;receipt=(Ref state/package-forged-leaf-receipt.json)})
$r=Package forged-leaf $package full 2 qualification_package_leaf_changed
$package.leaves=@($firstLeaf,$secondLeaf)
$r=Package restored $package summary
Assert ($r.data.receiptBlake3 -eq $combined.data.receiptBlake3) 'restored package'
Save state/package-analysis.json ([ordered]@{format='wa10b-package-fixture-v1';files=81;leaves=2;observations=2;semanticChecks=1;refusals=7;exactReceipt=$combined.data.receiptBlake3;fullBytes=$combined.bytes;summaryBytes=$compact.bytes;directNativeAuditMatched=$true;fullQualificationEstablished=$false})
'WA10b hierarchical evidence, exact benchmark audit and stale package refusal passed'
