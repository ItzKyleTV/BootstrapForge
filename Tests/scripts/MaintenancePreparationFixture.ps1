param([string]$Graph,[string]$Cli,[string]$Root,[string]$Evidence,[string]$Phase)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false)
function Assert($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$Root/$p",[string]$s,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 20 -Compress)}
function Digest($p){$x=& $Cli stat --workspace $Root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $x.file.blake3) "hash $p";$x.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Pack($name,$m,$mode='full',$code=0,$reason=''){
    $p="maintenance-$name-selection.json";Save $p $m
    $raw=[string](& $Graph --prepare-maintenance --workspace $Root --manifest $p --expect-manifest (Digest $p) --mode $mode);$rc=$LASTEXITCODE
    Raw "maintenance-$name-result.json" $raw;$r=$raw|ConvertFrom-Json
    Assert ($rc -eq $code) "$name rc=$rc expected=$code $raw"
    if($reason){Assert ($r.reason -eq $reason) "reason $name $($r.reason) expected $reason"}
    if(!$code){Assert ($r.freshEndpointChecks -eq 2 -and ($r.configurations -join ',') -eq 'Release,Debug' -and !$r.approvalAuthority -and !$r.workspaceChanged -and !$r.configurationExecuted -and $r.requiresFullQualification -and $r.headers.Count -eq 1 -and $r.headers[0].underSelectedBuild) 'scope'}
    [pscustomobject]@{data=$r;bytes=$enc.GetByteCount($raw)+1}
}
$header='build/component/generated/value.hpp'
$m=[ordered]@{format='maintenance-preparation-v1';workspace=$Root.Replace('\','/').ToLowerInvariant();release=(Ref ar-manifest.json);debug=(Ref ad-manifest.json);headers=@((Ref $header))}
$original=Digest component/managed-sources.cmake
if($Phase -eq 'initial'){
    $r=Pack initial $m
    Assert ($r.data.status -eq 'unchanged' -and $null -eq $r.data.proposal -and !$r.data.nativeApprovalRequired -and $r.data.added.Count -eq 0 -and $r.data.removed.Count -eq 0) 'initial no-op'
}else{
    $full=Pack delta $m;$compact=Pack compact $m summary
    $f=$full.data;$c=$compact.data
    Assert ($f.status -eq 'ready_for_native_approval' -and $f.nativeApprovalRequired -and $f.added.Count -eq 1 -and $f.added[0] -eq 'src/new.cpp' -and $f.removed.Count -eq 1 -and $f.removed[0] -eq 'src/old.cpp' -and $f.retained[0] -eq 'src/main.cpp') 'source delta'
    Assert ($f.planBlake3 -eq $c.planBlake3 -and $compact.bytes -lt $full.bytes) 'compact identity'
    foreach($k in @('proposal','fullReview','compactReview')){
        Assert ($f.$k.blake3 -eq $c.$k.blake3 -and $f.$k.bytes -eq $c.$k.bytes -and $null -eq $c.$k.content) 'exact transport'
        Raw "maintenance-$k.bin" $f.$k.content
        Assert ((Digest "maintenance-$k.bin") -eq $f.$k.blake3 -and (Get-Item "$Root/maintenance-$k.bin").Length -eq $f.$k.bytes) 'transport fingerprint'
    }
    $fr=$f.fullReview.content|ConvertFrom-Json;$cr=$f.compactReview.content|ConvertFrom-Json
    Assert ($fr.plan.fingerprint -eq $f.planBlake3 -and $cr.plan.fingerprint -eq $f.planBlake3 -and $fr.operations.Count -eq 1 -and $fr.operations[0].path -eq 'component/managed-sources.cmake' -and $fr.operations[0].edit.originalBlake3 -eq $original) 'native review'
    $legacy=Get-Content "$Root/ar-delta.json" -Raw|ConvertFrom-Json
    Assert ($legacy.preview.proposalBlake3 -eq $f.proposal.blake3 -and $legacy.preview.proposedBlake3 -eq $fr.operations[0].edit.proposedBlake3 -and $legacy.preview.proposedContent -ceq $fr.operations[0].proposedContent.value) 'legacy exact oracle'
    # Relocation within the owned directory must produce add/remove, not a guessed rename.
    New-Item -ItemType Directory "$Root/component/src/moved"|Out-Null
    Move-Item "$Root/component/src/new.cpp" "$Root/component/src/moved/new.cpp"
    try{$r=Pack relocation $m;Assert ($r.data.added[0] -eq 'src/moved/new.cpp' -and $r.data.removed[0] -eq 'src/old.cpp') 'relocation'}finally{Move-Item "$Root/component/src/moved/new.cpp" "$Root/component/src/new.cpp";Remove-Item -LiteralPath "$Root/component/src/moved"}
    $bytes=[IO.File]::ReadAllBytes("$Root/$header")
    try{Raw $header ([IO.File]::ReadAllText("$Root/$header")+' ');$r=Pack header-drift $m summary 2 coordination_reference_changed}finally{[IO.File]::WriteAllBytes("$Root/$header",$bytes)}
    $r0=$m.release;$d0=$m.debug;$h0=$m.headers
    $m.release=$d0;$m.debug=$r0;$r=Pack swapped $m summary 2 maintenance_configuration
    $m.release=$r0;$m.debug=$r0;$r=Pack alias $m summary 2 maintenance_alias
    $m.debug=$d0;$m.headers=@($h0[0],$h0[0]);$r=Pack duplicate-header $m summary 2 maintenance_header_identity
    $m.headers=@((Ref component/src/main.cpp));$r=Pack source-as-header $m summary 2 maintenance_header_identity
    $m.headers=$h0;$m.debug=[ordered]@{path=$d0.path;blake3='1'*64};$r=Pack stale-selector $m summary 2 coordination_reference_changed
    $m.debug=$d0
    $r=Pack restored $m
    Assert ($r.data.planBlake3 -eq $f.planBlake3 -and $r.data.proposal.blake3 -eq $f.proposal.blake3 -and (Digest component/managed-sources.cmake) -eq $original) 'fresh restored review'
    Save maintenance-analysis.json ([ordered]@{format='wa20a-fixture-v1';fullBytes=$full.bytes;compactBytes=$compact.bytes;plan=$f.planBlake3;proposalBlake3=$f.proposal.blake3;proposedBlake3=$fr.operations[0].edit.proposedBlake3;headerBlake3=$h0[0].blake3;refusals=6;relocation=$true;nativeReviewMatched=$true})
}
Get-ChildItem $Root -File -Filter 'maintenance-*'|Copy-Item -Destination $Evidence -Force
'WA20a maintenance phase passed'
