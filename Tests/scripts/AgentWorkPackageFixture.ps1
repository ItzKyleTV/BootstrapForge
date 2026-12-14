param([string]$Graph,[string]$Cli,[string]$Root)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false);$workspace=$Root.Replace('\','/').ToLowerInvariant()
function Assert($c,$m){if(!$c){throw $m}}
function Raw($p,$v){[IO.File]::WriteAllText("$Root/$p",[string]$v,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 30 -Compress)}
function Digest($p){$r=& $Cli stat --workspace $Root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $r.file.blake3) "hash $p";$r.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Stage($id,$op,$p,$status){[ordered]@{id=$id;operation=$op;input=(Ref $p);expectedStatus=$status;resultMode='full';authorizeDispatch=$null;authorizeNative=$null}}
function InvokePackage($name,$m,$mode='full',$code=0,$reason='',$expected=$null){
    $p="state/work-$name-selection.json";Save $p $m;$h=Digest $p
    if($expected){$raw=[string](& $Graph --verify-work-package --workspace $Root --manifest $p --expect-manifest $h --expect-package $expected)}
    else{$raw=[string](& $Graph --prepare-work-package --workspace $Root --manifest $p --expect-manifest $h --mode $mode)}
    $rc=$LASTEXITCODE;Raw "state/work-$name-result.json" $raw;$r=$raw|ConvertFrom-Json
    Assert ($rc -eq $code) "package $name expected=$code got=$rc $raw"
    if($reason){Assert ($r.reason -eq $reason) "package $name reason=$($r.reason) expected=$reason"}
    if(!$code){
        Assert (!$r.participantAuthenticated -and !$r.approvalAuthority -and !$r.testsExecuted -and !$r.workspaceChanged -and $r.requiresFullQualification) 'scope'
        if($mode -eq 'full' -and !$expected){Raw "state/work-$name-package.json" $r.packageContent;Assert ((Digest "state/work-$name-package.json") -eq $r.packageBlake3 -and $enc.GetByteCount($r.packageContent) -eq $r.packageBytes) 'exact package bytes'}
        else{Assert ($null -eq $r.packageContent) 'compact content'}
    }
    [pscustomobject]@{data=$r;bytes=$enc.GetByteCount($raw)}
}
New-Item -ItemType Directory "$Root/docs" -Force|Out-Null
Raw state/work-rule.txt 'Existing native approval and full regression remain required.'
Raw state/work-old.txt 'Historical record.'
Raw state/work-extra.txt 'Additional unselected record.'
function Record($id,$p,$statement){[ordered]@{id=$id;kind='convention';statement=$statement;origin='documented';recordedDate='2026-12-05';evidence=@(Ref $p)}}
$old=Record old state/work-old.txt 'Previous rule.'
$active=Record active state/work-rule.txt 'Use native approvals and full qualification.';$active.supersedes='old'
$unselected=Record unselected state/work-extra.txt 'Unselected evidence.'
$knowledge=[ordered]@{schemaVersion=1;project='fixture';revision=2;records=@($old,$active,$unselected)}
Save docs/AgentKnowledge.json $knowledge
Raw state/work-extra.txt 'Changed unselected evidence.'
# A large, explicitly selected source excerpt; no compiler/build run by packager.
Raw src/work.hpp ("#pragma once"+[char]10+(' // selected source context '+('x'*72)+[char]10)*100)
$source=Ref src/a.cpp;$extra=Ref src/work.hpp
$stages=@((Stage verify verify_reference src/a.cpp matched),(Stage review review_edit state/edit-review.json ready_for_native_approval),(Stage plan select_build state/build-selection.json focused))
$task=[ordered]@{format='agent-task-run-v1';workspace=$workspace;task='handoff';stages=$stages}
Save state/work-task.json $task
$m=[ordered]@{format='agent-work-package-selection-v1';workspace=$workspace;task='handoff';sender='Rogue';recipient='Codex';brief='Review the proposed fixture edit and independently verify the selected plan.';acceptance=@('Check native plan fingerprints.','Preserve RUN_SERIAL and require full qualification.');knowledge=[ordered]@{manifest=(Ref docs/AgentKnowledge.json);records=@('active')};sources=@([ordered]@{source=$source;startLine=1;endLine=1},[ordered]@{source=$extra;startLine=1;endLine=101});verificationTask=(Ref state/work-task.json);qualification=$null}
$full=InvokePackage initial $m
& "$PSScriptRoot/EvidenceReuseFixture.ps1" -Graph $Graph -Cli $Cli -Root $Root -Operation work_package -InputPath state/work-initial-selection.json -ExpectedArtifact $full.data.packageBlake3 -WatchedPath src/a.cpp
& "$PSScriptRoot/WorkflowProfileAdapterFixture.ps1" -Graph $Graph -Cli $Cli -Root $Root -Operation work_package -InputPath state/work-initial-selection.json -ExpectedArtifact $full.data.packageBlake3
$compact=InvokePackage compact $m summary
$received=InvokePackage receive $m summary 0 '' $full.data.packageBlake3
Assert ($received.data.status -eq 'independently_matched' -and $compact.data.packageBlake3 -eq $full.data.packageBlake3 -and $received.data.packageBlake3 -eq $full.data.packageBlake3 -and $compact.bytes -lt $full.bytes) 'receiver exact identity'
$p=$full.data.packageContent|ConvertFrom-Json
Assert ($p.knowledge.records.Count -eq 1 -and $p.knowledge.records[0].id -eq 'active' -and $p.sources.Count -eq 2 -and $p.verification.stages.Count -eq 3 -and $p.contentTrust -eq 'untrusted_workspace_data') 'package structure'
$plan=$p.verification.stages[2].receiptBytes|ConvertFrom-Json
Assert ($plan.status -eq 'focused' -and $plan.selection.configuration -eq 'Release' -and $plan.selection.selectedRunSerialTests -contains 'ATest' -and $plan.selection.requiresFullQualification) 'native plan'
foreach($s in $p.verification.stages){Raw "state/work-native-$($s.id).json" $s.receiptBytes;Assert ((Digest "state/work-native-$($s.id).json") -eq $s.receiptBlake3) 'exact native receipt'}
$wrong='1'*64
$r=InvokePackage wrong-hash $m summary 2 work_package_digest_mismatch $wrong
$m.knowledge.records=@('old');$r=InvokePackage superseded $m summary 2 work_package_knowledge_inactive;$m.knowledge.records=@('active')
$m.knowledge.records=@('unselected');$r=InvokePackage stale-knowledge $m summary 2 coordination_reference_changed;$m.knowledge.records=@('active')
$m.sender='Codex';$r=InvokePackage wrong-participant $m summary 2 work_package_participants;$m.sender='Rogue'
$m.sources[0].endLine=100;$r=InvokePackage incomplete-range $m summary 2 work_package_context_refused;$m.sources[0].endLine=1
$original=[IO.File]::ReadAllBytes("$Root/src/work.hpp");Raw src/work.hpp 'changed source'
$r=InvokePackage stale-source $m summary 2 coordination_reference_changed
[IO.File]::WriteAllBytes("$Root/src/work.hpp",$original)
$task.stages=@($stages[0],$stages[1]);Save state/work-no-plan.json $task;$tr=$m.verificationTask;$m.verificationTask=Ref state/work-no-plan.json
$r=InvokePackage no-test-selector $m summary 2 work_package_test_selector
$bad=Stage apply verify_reference src/a.cpp matched;$bad.operation='apply_edit';$task.stages=@($stages[2],$bad);Save state/work-unsafe-task.json $task;$m.verificationTask=Ref state/work-unsafe-task.json
$r=InvokePackage mutation $m summary 2 work_package_read_only_task
$m.verificationTask=$tr;$task.stages=$stages
# Attach independently regenerated retained leaf evidence for a return handoff.
$leaf=[ordered]@{format='agent-qualification-selection-v1';workspace=$workspace;task='handoff';prior=$null;files=@([ordered]@{path='src/a.cpp';role='source';expectBlake3=$source.blake3});observations=@()}
Save state/work-leaf-selection.json $leaf;$lr=Ref state/work-leaf-selection.json
$raw=[string](& $Graph --prepare-qualification --workspace $Root --manifest $lr.path --expect-manifest $lr.blake3 --mode full)
Assert ($LASTEXITCODE -eq 0) 'native leaf';Raw state/work-leaf-result.json $raw;$q=$raw|ConvertFrom-Json;Raw state/work-leaf-receipt.json $q.receiptBytes
$m.qualification=[ordered]@{selection=$lr;receipt=(Ref state/work-leaf-receipt.json)}
$m.sender='Codex';$m.recipient='Rogue'
$return=InvokePackage returned $m
$check=InvokePackage return-receive $m summary 0 '' $return.data.packageBlake3
Assert ($check.data.status -eq 'independently_matched' -and $check.data.qualification.files -eq 1 -and !$check.data.qualification.fullQualificationEstablished) 'return evidence'
$forged=$q.receiptBytes|ConvertFrom-Json;$forged.files[0].bytes=0;Save state/work-forged-leaf.json $forged;$m.qualification.receipt=Ref state/work-forged-leaf.json
$r=InvokePackage forged-leaf $m summary 2 qualification_package_leaf_changed
Assert ((Digest src/a.cpp) -eq $source.blake3 -and (Digest src/work.hpp) -eq $extra.blake3) 'read only'
Save state/work-qualification.json ([ordered]@{format='wa14-fixture-v1';sources=2;knowledgeRecords=1;verificationStages=3;exactPackages=2;receiverMatches=2;refusals=9;fullBytes=$full.bytes;summaryBytes=$compact.bytes;returnedBytes=$return.bytes;initialPackage=$full.data.packageBlake3;returnPackage=$return.data.packageBlake3;nativeTestPlanVerified=$true;actualAgentsAuthenticated=$false;testsExecuted=$false})
'WA14 work package and independent native receiver verification passed'
