param([Parameter(Mandatory=$true)][string]$Recovery,[Parameter(Mandatory=$true)][string]$Cli)
$ErrorActionPreference='Stop'
$root=Join-Path $env:TEMP ('bf-checkpoint-'+[Guid]::NewGuid().ToString('N'))
$enc=[Text.UTF8Encoding]::new($false)
New-Item -ItemType Directory "$root/docs","$root/state","$root/out/agent-checkpoints"|Out-Null
"fixture=$($root.Replace('\','/'))"
function Assert($c,$m){if(!$c){throw $m}}
function WriteText($p,$v){[IO.File]::WriteAllText("$root/$p",[string]$v,$enc)}
function Save($p,$v){WriteText $p ($v|ConvertTo-Json -Depth 20 -Compress)}
function Digest($p){$r=& $Cli stat --workspace $root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $r.file.blake3) "hash $p";$r.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Evidence($id,$p){[ordered]@{id=$id;path=$p;blake3=(Digest $p)}}
function Row($id,$statement,$ids){[ordered]@{id=$id;statement=$statement;evidenceIds=@($ids)}}
function Prepare($name,$selector,$code=0,$reason=''){
    $p="state/$name-selection.json";Save $p $selector;$h=Digest $p
    $raw=[string](& $Recovery --prepare-checkpoint $p --workspace $root --expect-blake3 $h)
    $rc=$LASTEXITCODE;WriteText "state/$name-preparation.json" $raw;$r=$raw|ConvertFrom-Json
    Assert ($rc -eq $code) "prepare $name expected=$code got=$rc $raw"
    if($reason){Assert ($r.reason -eq $reason) "prepare $name reason $($r.reason) expected $reason"}
    if(!$code){Assert ($r.status -eq 'ready_for_publication' -and !$r.publicationStarted -and !$r.activeHeadChanged -and !$r.approvalAuthority -and !$r.archivePublished -and !$r.checkpointPublished) 'preparation flags'}
    [pscustomobject]@{path=$p;hash=$h;prepared=(Digest "state/$name-preparation.json");data=$r}
}
function Publish($name,$s,$code=0,$reason='',$auth=$null,$prepared=$null){
    if(!$auth){$auth=$s.hash};if(!$prepared){$prepared=$s.prepared}
    $raw=[string](& $Recovery --publish-checkpoint $s.path --workspace $root --expect-blake3 $s.hash --expect-preparation $prepared --authorize-publication $auth)
    $rc=$LASTEXITCODE;WriteText "state/$name-publication.json" $raw;$r=$raw|ConvertFrom-Json
    Assert ($rc -eq $code) "publish $name expected=$code got=$rc $raw"
    if($reason){Assert ($r.reason -eq $reason) "publish $name reason $($r.reason) expected $reason"}
    if(!$code){Assert ($r.status -eq 'checkpoint_published' -and $r.archivePublished -and $r.checkpointPublished -and $r.publicationStarted -and !$r.activeHeadChanged -and !$r.approvalAuthority -and !$r.residualArtifactPossible) 'publication flags'}
    $r
}
WriteText state/retained.txt 'retained evidence'
WriteText state/old.txt 'old evidence'
WriteText state/new.txt 'new evidence'
$old=[ordered]@{schemaVersion=1;project='Fixture';revision=1;currentTask=(Row current 'prior current' @('old'));nextTasks=@((Row next 'next task' @('retained')));blockers=@((Row blocker 'keep blocker' @('retained')));decisions=@();evidence=@((Evidence retained state/retained.txt),(Evidence old state/old.txt))}
$active='docs/AgentTaskState.json';Save $active $old;$oldHash=Digest $active
$archive='out/agent-checkpoints/revision-2-previous.json';$published='out/agent-checkpoints/revision-2.json'
$new=[ordered]@{schemaVersion=1;project='Fixture';revision=2;currentTask=(Row next 'next task' @('retained','new'));nextTasks=@();blockers=$old.blockers;decisions=@((Row done 'completed prior task' @('archive','new')));evidence=@($old.evidence[0],(Evidence new state/new.txt),[ordered]@{id='archive';path=$archive;blake3=$oldHash})}
Save state/draft.json $new
$sel=[ordered]@{format='agent-recovery-checkpoint-selection-v1';previous=(Ref $active);draft=(Ref state/draft.json);expectedRevision=1;retireEvidence=@('old');retireRecords=@('current')}
$good=Prepare ready $sel
Assert ($good.data.candidateCounts.matched -eq 3 -and $good.data.revision -eq 2 -and $good.data.evidenceChanges.Count -eq 3 -and $good.data.removedRecords.Count -eq 1 -and !(Test-Path "$root/$archive") -and !(Test-Path "$root/$published")) 'prepare no mutation'
$again=Prepare repeated $sel
# Selection paths differ, selected exact manifest bytes do not; result is deterministic.
Assert ($again.prepared -eq $good.prepared) 'deterministic preparation'
$wrong='1'*64
$r=Publish unauthorized $good 2 checkpoint_authorization $wrong
$r=Publish wrong-preparation $good 2 checkpoint_preparation_digest $null $wrong
$sel.retireEvidence=@();$r=Prepare silent-prune $sel 2 checkpoint_retirement_mismatch;$sel.retireEvidence=@('old')
$sel.retireRecords=@();$r=Prepare silent-record-removal $sel 2 checkpoint_retirement_mismatch;$sel.retireRecords=@('current')
$sel.expectedRevision=2;$r=Prepare wrong-revision $sel 2 checkpoint_revision_binding;$sel.expectedRevision=1
$new.revision=3;Save state/skipped-draft.json $new;$original=$sel.draft;$sel.draft=Ref state/skipped-draft.json
$r=Prepare skipped-revision $sel 2 checkpoint_revision_binding
$new.revision=2;$sel.draft=$original
# Exact rehashed draft without archive cannot qualify.
$evidence=$new.evidence;$new.evidence=@($evidence[0],$evidence[1]);$new.decisions=@((Row done 'completed prior task' @('new')))
Save state/no-archive.json $new;$sel.draft=Ref state/no-archive.json
$r=Prepare missing-archive $sel 2 checkpoint_archive_required
$new.evidence=$evidence;$new.decisions=@((Row done 'completed prior task' @('archive','new')));$sel.draft=$original
WriteText state/new.txt 'stale selected evidence'
$r=Prepare stale-evidence $sel 2 checkpoint_candidate_evidence
WriteText state/new.txt 'new evidence'
$oldBytes=[IO.File]::ReadAllText("$root/$active");WriteText $active ($oldBytes+' ')
$r=Publish stale-predecessor $good 2 checkpoint_reference_changed
WriteText $active $oldBytes
# A pending artifact collision must not overwrite or delete anything.
WriteText "$published.pending" 'competing pending'
$r=Publish collision $good 2 checkpoint_destination_exists
Assert ([IO.File]::ReadAllText("$root/$published.pending") -eq 'competing pending' -and !(Test-Path "$root/$archive")) 'collision preserved'
# Remove only disposable fixture's own collision before actual publication.
Remove-Item -LiteralPath "$root/$published.pending"
$new.currentTask.statement='competing candidate'
Save state/competing.json $new;$sel.draft=Ref state/competing.json
$competing=Prepare competing $sel
$sel.draft=$original;$new.currentTask.statement='next task'
$r=Publish success $good
Assert ((Digest $archive) -eq $oldHash -and (Digest $published) -eq $original.blake3 -and (Digest $active) -eq $oldHash) 'exact immutable pair and unchanged head'
$r=Publish replay $good 2 checkpoint_destination_exists
$r=Publish competing $competing 2 checkpoint_destination_exists
$raw=[string](& $Recovery --workspace $root --snapshot $published --expect-blake3 $original.blake3)
Assert ($LASTEXITCODE -eq 0) 'native published recovery';WriteText state/published-recovery.json $raw
$r=$raw|ConvertFrom-Json;Assert ($r.revision -eq 2 -and $r.counts.matched -eq 3 -and !$r.automaticResume) 'published recovery identity'
# Second successive revision uses explicitly selected prior published snapshot.
$archive3='out/agent-checkpoints/revision-3-previous.json';$published3='out/agent-checkpoints/revision-3.json'
$third=[ordered]@{schemaVersion=1;project='Fixture';revision=3;currentTask=$new.currentTask;nextTasks=@();blockers=$new.blockers;decisions=$new.decisions;evidence=@($new.evidence)+@([ordered]@{id='archive2';path=$archive3;blake3=$original.blake3})}
Save state/third.json $third
$sel3=[ordered]@{format='agent-recovery-checkpoint-selection-v1';previous=(Ref $published);draft=(Ref state/third.json);expectedRevision=2;retireEvidence=@();retireRecords=@()}
$s3=Prepare third $sel3
$r=Publish third $s3
Assert ((Digest $archive3) -eq $original.blake3 -and (Digest $published3) -eq $sel3.draft.blake3 -and (Digest $active) -eq $oldHash) 'successive revision'
# Prior evidence drift can be deliberately retired; never silently ignored.
WriteText state/new.txt 'updated evidence'
$archive4='out/agent-checkpoints/revision-4-previous.json';$published4='out/agent-checkpoints/revision-4.json'
$fourth=[ordered]@{schemaVersion=1;project='Fixture';revision=4;currentTask=$third.currentTask;nextTasks=@();blockers=$third.blockers;decisions=$third.decisions;evidence=@($third.evidence|Where-Object id -ne 'new')+@((Evidence new state/new.txt),[ordered]@{id='archive3';path=$archive4;blake3=$sel3.draft.blake3})}
Save state/fourth.json $fourth
$sel4=[ordered]@{format='agent-recovery-checkpoint-selection-v1';previous=(Ref $published3);draft=(Ref state/fourth.json);expectedRevision=3;retireEvidence=@();retireRecords=@()}
$r=Prepare unacknowledged-replacement $sel4 2 checkpoint_retirement_mismatch
$sel4.retireEvidence=@('new')
$s4=Prepare fourth $sel4
Assert ($s4.data.previousCounts.changed -eq 1 -and $s4.data.candidateCounts.matched -eq 5 -and @($s4.data.evidenceChanges|Where-Object change -eq 'replaced').Count -eq 1) 'explicit evidence replacement'
# Concurrent cooperating publications select the same fixed revision destinations.
$fourth.currentTask=Row next 'competing fourth task' @('retained','new')
Save state/fourth-competing.json $fourth
$sel4.draft=Ref state/fourth-competing.json
$c4=Prepare fourth-competing $sel4
function Launch($name,$s){
    $args='--publish-checkpoint '+$s.path+' --workspace "'+$root+'" --expect-blake3 '+$s.hash+' --expect-preparation '+$s.prepared+' --authorize-publication '+$s.hash
    $p=Start-Process -FilePath $Recovery -ArgumentList $args -RedirectStandardOutput "$root/state/$name-publication.json" -RedirectStandardError "$root/state/$name-stderr.txt" -PassThru -NoNewWindow
    $null=$p.Handle;return $p
}
$p1=Launch race-first $s4;$p2=Launch race-second $c4
try{Assert ($p1.WaitForExit(15000) -and $p2.WaitForExit(15000)) 'concurrent publication timeout'}catch{foreach($p in @($p1,$p2)){if(!$p.HasExited){$p.Kill();$p.WaitForExit()}};throw}
$codes=@($p1.ExitCode,$p2.ExitCode)
Assert (@($codes|Where-Object {$_ -eq 0}).Count -eq 1 -and @($codes|Where-Object {$_ -in 2,8}).Count -eq 1) 'competing publications must have one winner'
$winner=if($p1.ExitCode -eq 0){$s4}else{$c4}
$loser=if($p1.ExitCode -eq 0){'race-second'}else{'race-first'}
$raceResult=Get-Content "$root/state/$loser-publication.json" -Raw|ConvertFrom-Json
Assert ($raceResult.reason -in @('checkpoint_destination_exists','checkpoint_stage_collision_or_unavailable','checkpoint_publication_uncertain') -and !$raceResult.activeHeadChanged) 'competing publication refusal'
Assert ((Digest $archive4) -eq $sel3.draft.blake3 -and (Digest $published4) -eq $winner.data.published.blake3 -and (Digest $active) -eq $oldHash) 'race winner exact archive/candidate'
$raw=[string](& $Recovery --workspace $root --snapshot $published4 --expect-blake3 $winner.data.published.blake3)
Assert ($LASTEXITCODE -eq 0) 'revision four recovery';WriteText state/revision4-recovery.json $raw
Save state/qualification.json ([ordered]@{format='wa13-checkpoint-fixture-v1';publishedRevisions=@(2,3,4);refusals=14;preparations=6;exactArchives=3;exactCandidates=3;concurrentWinner=1;concurrentRefusal=1;revision4Blake3=$winner.data.published.blake3;activeHeadUnchanged=$true;previousBlake3=$oldHash;revision2Blake3=$original.blake3;revision3Blake3=$sel3.draft.blake3})
# WA25: simulate interruption after the exact archive was published, before the
# successor was published. Never infer completion or automatically remove artifacts.
$archive5='out/agent-checkpoints/revision-5-previous.json';$published5='out/agent-checkpoints/revision-5.json'
$fifth=Get-Content "$root/$published4" -Raw|ConvertFrom-Json
$fifth.revision=5
$fifth.evidence=@($fifth.evidence)+@([ordered]@{id='archive4';path=$archive5;blake3=(Digest $published4)})
Save state/fifth.json $fifth
$sel5=[ordered]@{format='agent-recovery-checkpoint-selection-v1';previous=(Ref $published4);draft=(Ref state/fifth.json);expectedRevision=4;retireEvidence=@();retireRecords=@()}
$s5=Prepare fifth $sel5
Copy-Item -LiteralPath "$root/$published4" -Destination "$root/$archive5"
$archiveHash=Digest $archive5
$r=Publish archive-only $s5 2 checkpoint_destination_exists
Assert ((Digest $archive5) -eq $archiveHash -and !(Test-Path "$root/$published5") -and (Digest $active) -eq $oldHash) 'partial archive preserved, no head change'
$pending5="$published5.pending";WriteText $pending5 'torn successor fixture'
$r=Publish torn-successor $s5 2 checkpoint_destination_exists
Assert ([IO.File]::ReadAllText("$root/$pending5") -eq 'torn successor fixture' -and (Digest $archive5) -eq $archiveHash -and !(Test-Path "$root/$published5")) 'torn successor preserved'
$raw=[string](& $Recovery --workspace $root --snapshot $published5 --expect-blake3 $sel5.draft.blake3)
Assert ($LASTEXITCODE -eq 2) 'missing successor must not resolve as success';WriteText state/missing-successor-recovery.json $raw
$raw=[string](& $Recovery --workspace $root --snapshot $published4 --expect-blake3 $archiveHash)
Assert ($LASTEXITCODE -eq 0) 'explicit last complete revision remains recoverable';WriteText state/prior-after-interruption.json $raw
$r=$raw|ConvertFrom-Json
Assert ($r.revision -eq 4 -and !$r.automaticResume -and (Digest $active) -eq $oldHash) 'no implicit head switch'
Save state/interruption-qualification.json ([ordered]@{format='wa25-partial-checkpoint-fixture-v1';simulatedInterruption=$true;actualCrash=$false;archiveBlake3=$archiveHash;archivePreserved=$true;pendingPreserved=$true;successorMissing=$true;priorRevision=4;activeHeadUnchanged=$true;automaticRetry=$false})
'WA13 native checkpoint preparation and immutable publication passed; WA25 partial archive and torn successor controls passed'
# Project-profile verification shares the recovery executable; independently isolated fixture.
& "$PSScriptRoot/ProjectWorkflowProfileTests.ps1" -Recovery $Recovery -Cli $Cli
