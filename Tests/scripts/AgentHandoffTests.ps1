param([Parameter(Mandatory=$true)][string]$Recovery,[Parameter(Mandatory=$true)][string]$Cli)
$ErrorActionPreference='Stop'
$root=Join-Path $env:TEMP ('bf-handoff-'+[Guid]::NewGuid().ToString('N'))
$enc=[Text.UTF8Encoding]::new($false)
New-Item -ItemType Directory "$root/state","$root/out/agent-mailbox"|Out-Null
"fixture=$($root.Replace('\','/'))"
function A($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$root/$p",[string]$s,$enc)}
function Hash($p){$x=& $Cli stat --workspace $root --path $p --hash --json|ConvertFrom-Json;A ($LASTEXITCODE -eq 0 -and $x.file.blake3) "hash $p";$x.file.blake3}
function Save($name,$j){$p="state/$name.json";Raw $p ($j|ConvertTo-Json -Depth 10 -Compress);[pscustomobject]@{path=$p;hash=(Hash $p);data=$j}}
function Message($name,$id,$stage,$sender,$recipient,$previous,$payload){
    Raw "state/$name-payload.txt" $payload
    Save $name ([ordered]@{format='agent-handoff-message-v1';workspace=$root.Replace('\','/').ToLowerInvariant();taskId=$id;stage=$stage;sender=$sender;recipient=$recipient;previousBlake3=$previous;payload=$payload;payloadBlake3=(Hash "state/$name-payload.txt")})
}
function P($name,$s,$req,$code=0,$reason='',$auth=$null){
    if(!$auth){$auth=$s.hash}
    $raw=[string](& $Recovery --publish-handoff $s.path --workspace $root --expect-blake3 $s.hash --expect-request $req --authorize-publication $auth)
    $rc=$LASTEXITCODE;Raw "state/$name-publication.json" $raw;$r=$raw|ConvertFrom-Json
    A ($rc -eq $code) "publish $name expected=$code got=$rc $raw"
    if($reason){A ($r.reason -eq $reason) "publish $name reason $($r.reason) expected $reason"}
    if(!$code){A ($r.status -eq 'published' -and $r.messageVerified -and $r.publicationStarted -and !$r.residualArtifactPossible -and !$r.agentIdentityAuthenticated -and !$r.resultClaimsVerified -and !$r.executionAuthorized -and !$r.automaticDispatch -and !$r.approvalAuthority) 'publication flags';A ((Hash $r.message.path) -eq $s.hash) 'exact bytes'}
    $r
}
function I($name,$id,$req,$code=0,$reason=''){
    $raw=[string](& $Recovery --inspect-handoff $id --workspace $root --expect-request $req)
    $rc=$LASTEXITCODE;Raw "state/$name-inspect.json" $raw;$r=$raw|ConvertFrom-Json
    A ($rc -eq $code) "inspect $name expected=$code got=$rc $raw"
    if($reason){A ($r.reason -eq $reason) "inspect $name reason $($r.reason) expected $reason"}
    if(!$code){A (!$r.agentIdentityAuthenticated -and !$r.resultClaimsVerified -and !$r.executionAuthorized -and !$r.automaticDispatch -and !$r.approvalAuthority) 'status flags'}
    $r
}
$id='a'*64;$id2='b'*64;$wrong='1'*64
$q=Message request $id request Rogue Codex $null "Inspect exact fixture bytes.`nDo not execute anything."
$r=I empty $id $q.hash;A ($r.status -eq 'request_missing' -and $r.records.Count -eq 0) 'empty'
$r=P unauthorized $q $q.hash 2 handoff_authorization $wrong
$r=P wrong-request $q $wrong 2 handoff_request_digest
$skip=Message skip $id result Codex Rogue $q.hash 'Skipped acknowledgement'
$r=P skipped $skip $q.hash 2 handoff_stage_or_replay
$r=P request $q $q.hash;$r=I requested $id $q.hash;A ($r.status -eq 'awaiting_ack' -and $r.records.Count -eq 1) 'request'
$r=P duplicate $q $q.hash 2 handoff_stage_or_replay
$r=I wrong-request $id $wrong 2 handoff_request_digest
$bad=Message wrong-role $id ack Rogue Codex $q.hash 'Wrong direction'
$r=P wrong-role $bad $q.hash 2 handoff_chain
$bad=Message wrong-link $id ack Codex Rogue $wrong 'Wrong link'
$r=P wrong-link $bad $q.hash 2 handoff_chain
$ack=Message ack $id ack Codex Rogue $q.hash 'Acknowledged only; not an authorization.'
$bad=Message bad-payload $id ack Codex Rogue $q.hash 'Payload'
$bad.data.payload='Changed';$bad=Save bad-payload $bad.data
$r=P wrong-payload $bad $q.hash 2 handoff_payload
$r=P ack $ack $q.hash;$r=I acked $id $q.hash;A ($r.status -eq 'awaiting_result' -and $r.records.Count -eq 2) 'ack'
$result=Message result $id result Codex Rogue $ack.hash 'Synthetic test result; no real Codex delivery.'
$r=P result $result $q.hash;$r=I resulted $id $q.hash;A ($r.status -eq 'awaiting_review' -and $r.records.Count -eq 3) 'result'
$review=Message review $id review Rogue Codex $result.hash 'Synthetic review; claims not independently verified.'
$r=P review $review $q.hash;$r=I reviewed $id $q.hash;A ($r.status -eq 'review_recorded' -and $r.records.Count -eq 4 -and $null -eq $r.nextStage) 'review'
$r=P repeated-review $review $q.hash 2 handoff_stage_or_replay
$published="out/agent-mailbox/$id-result.json";$old=[IO.File]::ReadAllText("$root/$published")
Raw $published ($old+' ')
$r=I tampered $id $q.hash 2 handoff_chain
Raw $published $old
$r=I restored $id $q.hash;A ($r.status -eq 'review_recorded') 'restore'
# Reverse direction, pending marker, occupied stage and gap on disposable fixture.
$q2=Message reverse $id2 request Codex Rogue $null 'Reverse request'
$pending="out/agent-mailbox/$id2-request.json.pending";Raw $pending 'fixture pending marker'
$r=P pending $q2 $q2.hash 2 handoff_pending_or_unavailable
$r=I pending $id2 $q2.hash 2 handoff_pending_or_unavailable
Remove-Item -LiteralPath "$root/$pending"
$gap="out/agent-mailbox/$id2-result.json";Raw $gap 'fixture gap'
$r=I gap $id2 $q2.hash 2 handoff_chain_gap
Remove-Item -LiteralPath "$root/$gap"
$r=P reverse $q2 $q2.hash
$a2=Message reverse-ack $id2 ack Rogue Codex $q2.hash 'Reverse acknowledgement'
$r=P reverse-ack $a2 $q2.hash
$r2=Message reverse-result $id2 result Rogue Codex $a2.hash 'Reverse result'
$r=P reverse-result $r2 $q2.hash
$v2=Message reverse-review $id2 review Codex Rogue $r2.hash 'Reverse review'
$r=P reverse-review $v2 $q2.hash
$r=I reverse-final $id2 $q2.hash;A ($r.status -eq 'review_recorded' -and $r.records.Count -eq 4) 'reverse complete'
A ((Get-ChildItem "$root/out/agent-mailbox" -File).Count -eq 8) 'immutable files'
'WA24 handoff fixture passed: 8 exact publications, 13 negative controls; synthetic participants only.'
