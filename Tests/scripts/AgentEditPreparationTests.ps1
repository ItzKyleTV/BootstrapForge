param([Parameter(Mandatory=$true)][string]$Graph,[Parameter(Mandatory=$true)][string]$Cli,[Parameter(Mandatory=$true)][string]$Process)
$ErrorActionPreference='Stop'
$root=Join-Path $env:TEMP ('bf-task-evidence-wa12-'+[Guid]::NewGuid().ToString('N'))
$enc=[Text.UTF8Encoding]::new($false)
New-Item -ItemType Directory "$root/src","$root/state","$root/.bootstrapforge/journals"|Out-Null
$workspace=$root.Replace('\','/').ToLowerInvariant()
"fixture=$($root.Replace('\','/'))"
function Assert($c,$m){if(!$c){throw $m}}
function WriteText($p,$v){[IO.File]::WriteAllText("$root/$p",[string]$v,$enc)}
function Save($p,$v){WriteText $p ($v|ConvertTo-Json -Depth 25 -Compress)}
function Digest($p){$j=& $Cli stat --workspace $root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $j.file.blake3) "hash $p";$j.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Edit($name,$anchor,$offset,$replacement){WriteText "state/$name-anchor.bin" $anchor;[ordered]@{anchor=$anchor;anchorBlake3=(Digest "state/$name-anchor.bin");offset=$offset;replacement=$replacement}}
function Prepare($name,$m,$mode='full',$code=0,$reason=''){
    $p="state/$name-selection.json";Save $p $m;$h=Digest $p
    $raw=[string](& $Graph --prepare-agent-edit --workspace $root --manifest $p --expect-manifest $h --mode $mode)
    $rc=$LASTEXITCODE;WriteText "state/$name-result.json" $raw;$r=$raw|ConvertFrom-Json
    Assert ($rc -eq $code) "prepare $name rc=$rc expected=$code $raw"
    if($reason){Assert ($r.reason -eq $reason) "prepare $name reason=$($r.reason) expected=$reason"}
    if(!$code){
        Assert ($r.status -eq 'ready_for_native_approval' -and $r.nativeApprovalRequired -and !$r.approvalAuthority -and !$r.workspaceChanged -and $r.requiresFullQualification) 'preparation flags'
        foreach($k in @('proposal','fullReview','compactReview')){
            $v=$r.$k
            if($mode -eq 'full'){WriteText "state/$name-$k.bin" $v.content;Assert ((Digest "state/$name-$k.bin") -eq $v.blake3 -and $enc.GetByteCount($v.content) -eq $v.bytes) 'artifact exact bytes'}else{Assert ($null -eq $v.content) 'summary leaked content'}
        }
    }
    [pscustomobject]@{data=$r;bytes=$enc.GetByteCount($raw)}
}
$a="int a(){return 0;}" + [char]10
$b="int b(){return 1;}" + [char]10
WriteText src/a.cpp $a;WriteText src/b.cpp $b
$aRef=Ref src/a.cpp;$bRef=Ref src/b.cpp
$e1=Edit first 'return 0;' 8 'return 10;'
$e2=Edit second 'return 10;' 8 'return 2;'
$e3=Edit third 'return 1;' 8 'return 3;'
$t1=[ordered]@{source=$aRef;edits=@($e1,$e2)};$t2=[ordered]@{source=$bRef;edits=@($e3)}
$m=[ordered]@{format='agent-edit-preparation-v1';workspace=$workspace;targets=@($t1,$t2)}
$full=Prepare valid $m
& "$PSScriptRoot/WorkflowProfileAdapterFixture.ps1" -Graph $Graph -Cli $Cli -Root $root -Operation edit_preparation -InputPath state/valid-selection.json -ExpectedArtifact $full.data.planBlake3
$summary=Prepare summary $m summary
Assert ($full.data.targets.Count -eq 2 -and $full.data.editCount -eq 3 -and $summary.data.planBlake3 -eq $full.data.planBlake3 -and $summary.bytes -lt $full.bytes) 'plan equivalence'
foreach($k in @('proposal','fullReview','compactReview')){Assert ($summary.data.$k.blake3 -eq $full.data.$k.blake3) 'summary digest'}
WriteText state/expected-a.cpp ($a.Replace('return 0;','return 2;'));WriteText state/expected-b.cpp ($b.Replace('return 1;','return 3;'))
Assert ($full.data.targets[0].proposedBlake3 -eq (Digest state/expected-a.cpp) -and $full.data.targets[1].proposedBlake3 -eq (Digest state/expected-b.cpp)) 'independent target oracle'
Assert ((Digest src/a.cpp) -eq $aRef.blake3 -and (Digest src/b.cpp) -eq $bRef.blake3) 'preparation source mutation'
$wrong='1'*64
$h=$e1.anchorBlake3;$e1.anchorBlake3=$wrong;$r=Prepare wrong-anchor $m full 2 edit_preparation_anchor_digest;$e1.anchorBlake3=$h
$e1.offset=9;$r=Prepare wrong-offset $m full 2 edit_preparation_offset_or_noop;$e1.offset=8
$v=$e1.replacement;$e1.replacement=$e1.anchor;$r=Prepare noop $m full 2 edit_preparation_offset_or_noop;$e1.replacement=$v
$e1.replacement='"""';$r=Prepare delimiter $m full 2 edit_preparation_literal;$e1.replacement=$v
$m.targets=@($t1,$t1);$r=Prepare duplicate $m full 2 edit_preparation_alias;$m.targets=@($t1,$t2)
WriteText src/a.cpp ($a+$a);$t1.source=Ref src/a.cpp;$r=Prepare ambiguous $m full 2 edit_preparation_anchor_unique
$t1.source=$aRef;$r=Prepare stale $m full 2 coordination_reference_changed
WriteText src/a.cpp $a
$t1.edits=@($e2,$e1);$r=Prepare order $m full 2 edit_preparation_anchor_unique;$t1.edits=@($e1,$e2)
$m.targets=@();$r=Prepare empty $m full 2 edit_preparation_target_bound;$m.targets=@($t1,$t2)
$restored=Prepare restored $m summary
Assert ($restored.data.planBlake3 -eq $full.data.planBlake3) 'restored plan'
# Native review and journal-backed task execution reuse exact generated artifacts.
$proposal=Ref state/valid-proposal.bin;$fr=Ref state/valid-fullReview.bin;$cr=Ref state/valid-compactReview.bin
Save state/review.json ([ordered]@{format='agent-task-edit-review-v1';proposal=$proposal;fullReview=$fr;compactReview=$cr})
$plan=$full.data.planBlake3
Save state/apply.json ([ordered]@{format='agent-task-edit-execution-v1';proposal=$proposal;fullReview=$fr;compactReview=$cr;journalFile='multi.bfjournal';planBlake3=$plan})
$applyRef=Ref state/apply.json
$stages=@([ordered]@{id='review';operation='review_edit';input=(Ref state/review.json);expectedStatus='ready_for_native_approval';resultMode='full';authorizeDispatch=$null;authorizeNative=$null},[ordered]@{id='apply';operation='apply_edit';input=$applyRef;expectedStatus='edit_applied';resultMode='full';authorizeDispatch=$applyRef.blake3;authorizeNative=$plan})
Save state/task-multi.json ([ordered]@{format='agent-task-run-v1';workspace=$workspace;task='multi';stages=$stages})
$th=Digest state/task-multi.json
$raw=[string](& $Graph --run-agent-task --workspace $root --manifest state/task-multi.json --expect-manifest $th --authorize-task $th)
Assert ($LASTEXITCODE -eq 8) 'redirected approval refusal'
WriteText state/noninteractive.json $raw
$r=$raw|ConvertFrom-Json
Assert ($r.stageReceipts[1].reason -eq 'task_interactive_approval_required' -and (Digest src/a.cpp) -eq $aRef.blake3 -and (Digest src/b.cpp) -eq $bRef.blake3) 'no redirected mutation'
& $Process task-multi-fixture $Graph $root state/task-multi.json unused $th unused unused "$root/state/apply-result.json" "$root/state/apply-stderr.txt"
Assert ($LASTEXITCODE -eq 0) 'test-only native console application'
$r=Get-Content "$root/state/apply-result.json" -Raw|ConvertFrom-Json
$native=$r.stageReceipts[1].receiptBytes|ConvertFrom-Json
Assert ($r.status -eq 'completed' -and $native.journalAndTargetsVerified -and $native.nativeExitCode -eq 0 -and (Digest src/a.cpp) -eq $full.data.targets[0].proposedBlake3 -and (Digest src/b.cpp) -eq $full.data.targets[1].proposedBlake3) 'actual two-file apply'
WriteText state/native-apply.json $native.nativeReceiptBytes
Assert ((Digest state/native-apply.json) -eq $native.nativeReceiptBlake3) 'native exact receipt'
$receipt=$native.nativeReceiptBytes|ConvertFrom-Json
Assert ($receipt.recoveryJournal.approvals.changedFilesApproved -eq 2 -and $receipt.recoveryJournal.publication.state -eq 'published_verified') 'native approval evidence'
Save state/applied.json ([ordered]@{format='agent-task-applied-edit-v1';proposal=$proposal;fullReview=$fr;compactReview=$cr;applyReceipt=(Ref state/native-apply.json);journalFile='multi.bfjournal';journalFingerprint=$receipt.recoveryJournal.fingerprint})
Save state/task-verify.json ([ordered]@{format='agent-task-run-v1';workspace=$workspace;task='verify-multi';stages=@([ordered]@{id='verify';operation='verify_applied_edit';input=(Ref state/applied.json);expectedStatus='journal_and_targets_matched';resultMode='full';authorizeDispatch=$null;authorizeNative=$null})})
$th2=Digest state/task-verify.json
$raw=[string](& $Graph --run-agent-task --workspace $root --manifest state/task-verify.json --expect-manifest $th2 --authorize-task $th2)
Assert ($LASTEXITCODE -eq 0) 'native journal verification';WriteText state/verify-result.json $raw
$jh=$receipt.recoveryJournal.fingerprint
# Redirected native rollback still refuses interactive approval.
$ErrorActionPreference='Continue'
$raw=[string](& $Cli journal-rollback --workspace $root --journal-dir "$root/.bootstrapforge/journals" --journal-file multi.bfjournal --expect-journal-blake3 $jh --json 2>"$root/state/rollback-noninteractive-stderr.txt")
$rc=$LASTEXITCODE;$ErrorActionPreference='Stop'
WriteText state/rollback-noninteractive.json $raw
Assert ($rc -eq 5 -and (Digest src/a.cpp) -eq $full.data.targets[0].proposedBlake3 -and (Digest src/b.cpp) -eq $full.data.targets[1].proposedBlake3) 'redirected rollback refusal'
& $Process task-multi-rollback-fixture $Cli $root unused multi.bfjournal $jh unused unused "$root/state/rollback-result.json" "$root/state/rollback-stderr.txt"
Assert ($LASTEXITCODE -eq 0) 'actual native rollback'
$rollback=Get-Content "$root/state/rollback-result.json" -Raw|ConvertFrom-Json
Assert ($rollback.status -eq 'success' -and $rollback.workspaceChanged -and (Digest src/a.cpp) -eq $aRef.blake3 -and (Digest src/b.cpp) -eq $bRef.blake3) 'exact restoration of both originals'
$raw=[string](& $Cli journal-inspect --workspace $root --journal-dir "$root/.bootstrapforge/journals" --journal-file multi.bfjournal --json)
Assert ($LASTEXITCODE -eq 0) 'post-rollback journal inspect';WriteText state/rollback-inspection.json $raw
Save state/qualification.json ([ordered]@{format='wa12a-fixture-v1';targets=2;edits=3;refusals=11;fullBytes=$full.bytes;summaryBytes=$summary.bytes;nativeApplyVerified=$true;journalVerified=$true;rollbackVerified=$true;planBlake3=$plan})
'WA12a exact multi-file preparation and native journal-backed application passed'
