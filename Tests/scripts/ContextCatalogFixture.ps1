param([string]$Graph,[string]$Cli,[string]$Root,[string]$Phase)
$ErrorActionPreference='Stop';$enc=[Text.UTF8Encoding]::new($false)
function Assert($c,$m){if(!$c){throw $m}}
function Raw($p,$s){[IO.File]::WriteAllText("$Root/$p",[string]$s,$enc)}
function Save($p,$v){Raw $p ($v|ConvertTo-Json -Depth 30 -Compress)}
function Digest($p){$x=& $Cli stat --workspace $Root --path $p --hash --json|ConvertFrom-Json;Assert ($LASTEXITCODE -eq 0 -and $x.file.blake3) "hash $p";$x.file.blake3}
function Ref($p){[ordered]@{path=$p;blake3=(Digest $p)}}
function Entry($id,$name){[ordered]@{id=$id;selection=(Ref "state/$name-selection.json");index=(Ref "state/$name-index.json")}}
function Catalog($name,$m,$mode='full',$code=0,$reason=''){
    $p="state/catalog-$name-selection.json";Save $p $m
    $sw=[Diagnostics.Stopwatch]::StartNew();$raw=[string](& $Graph --prepare-context-catalog --workspace $Root --manifest $p --expect-manifest (Digest $p) --mode $mode);$rc=$LASTEXITCODE;$sw.Stop()
    Raw "state/catalog-$name-result.json" $raw;$r=$raw|ConvertFrom-Json
    Assert ($rc -eq $code) "$name exit $rc expected $code $raw"
    if($reason){Assert ($r.reason -eq $reason) "reason $name $($r.reason) expected $reason"}
    if(!$code){
        Assert ($r.status -eq 'catalog_matched' -and $r.freshEndpointChecks -eq 2 -and !$r.priorHistoryAuthenticated -and !$r.coverageVerified -and !$r.approvalAuthority -and !$r.workspaceChanged -and $r.requiresFullQualification) 'scope'
        if($mode -eq 'full'){
            Raw "state/catalog-$name.json" $r.catalogContent
            Assert ((Digest "state/catalog-$name.json") -eq $r.catalogBlake3 -and (Get-Item "$Root/state/catalog-$name.json").Length -eq $r.catalogBytes) 'catalog exact'
        }else{Assert ($null -eq $r.catalogContent) 'summary content'}
        foreach($x in $r.payloads){
            if($mode -eq 'summary' -or $x.knownMatched){Assert ($null -eq $x.content) 'omitted content'}
            else{Assert ($x.content -ceq [IO.File]::ReadAllText("$Root/$($x.index.path)") -and (Digest $x.index.path) -eq $x.index.blake3) 'exact index payload'}
        }
    }
    [pscustomobject]@{data=$r;bytes=$enc.GetByteCount($raw)+1;wallMs=$sw.Elapsed.TotalMilliseconds}
}
$workspace=$Root.Replace('\','/').ToLowerInvariant()
if($Phase -eq 'initial'){
    $inv='build/bf-dependencies/B/Release/inventory.txt'
    $raw=[string](& $Graph --observe-capture --workspace $Root --inventory $inv --expect-inventory (Digest $inv));Assert ($LASTEXITCODE -eq 0) 'second target capture';Raw state/catalog-b-capture.json $raw
    Save state/catalog-b-selection.json ([ordered]@{format='persistent-source-index-selection-v1';workspace=$workspace;capture=(Ref state/catalog-b-capture.json);prior=$null;strategy='fresh';names=@();changedPaths=@()})
    $raw=[string](& $Graph --prepare-source-index --workspace $Root --manifest state/catalog-b-selection.json --expect-manifest (Digest state/catalog-b-selection.json) --mode full);Assert ($LASTEXITCODE -eq 0) 'second target index'
    Raw state/catalog-b-index-result.json $raw;$r=$raw|ConvertFrom-Json;Raw state/catalog-b-index.json $r.indexContent
    Assert ((Digest state/catalog-b-index.json) -eq $r.indexBlake3) 'B exact'
    $a=Entry a-release fresh;$b=Entry b-release catalog-b;$d=Entry a-debug bridge-debug
    $m=[ordered]@{format='context-catalog-selection-v1';workspace=$workspace;prior=$null;contexts=@($a,$b,$d);evict=@();known=@()}
    $initial=Catalog initial $m;Assert ($initial.data.counts.added -eq 3 -and $initial.data.counts.knownMatched -eq 0) 'initial counts'
    $m.prior=Ref state/catalog-initial.json
    $full=Catalog repeat-full $m
    $m.known=@($m.contexts|ForEach-Object {[ordered]@{id=$_.id;blake3=$_.index.blake3}})
    $delta=Catalog repeat-delta $m;$summary=Catalog repeat-summary $m summary
    Assert ($delta.data.counts.unchanged -eq 3 -and $delta.data.counts.knownMatched -eq 3 -and $delta.data.indexBytes -eq $delta.data.knownIndexBytes -and $full.data.catalogBlake3 -eq $delta.data.catalogBlake3 -and $delta.data.catalogBlake3 -eq $summary.data.catalogBlake3 -and $delta.data.catalogBlake3 -eq $initial.data.catalogBlake3 -and $delta.bytes -lt $full.bytes) 'repeat delta identity'
    # All calls launch separate native processes. Explicitly resume one row in session adapter.
    $adapter=Join-Path (Split-Path $Cli) BootstrapForgeInspectionAdapter.exe
    $entry=$delta.data.payloads|Where-Object id -eq a-release
    $req=[ordered]@{schemaVersion=1;requests=@([ordered]@{selection=[ordered]@{operation='index';options=@('--path','src','--max-results','256','--index-baseline',$entry.index.path,'--expect-persistent-index',$entry.index.blake3)}})}
    Save state/catalog-resume-request.json $req
    $p=Start-Process $adapter -ArgumentList @('--workspace',('"' + $Root + '"')) -RedirectStandardInput "$Root/state/catalog-resume-request.json" -RedirectStandardOutput "$Root/state/catalog-resume-result.json" -RedirectStandardError "$Root/state/catalog-resume-error.txt" -PassThru -NoNewWindow
    $null=$p.Handle;Assert ($p.WaitForExit(20000) -and $p.ExitCode -eq 0) 'session resume'
    $r=Get-Content "$Root/state/catalog-resume-result.json" -Raw|ConvertFrom-Json;Assert ($r.transportComplete -and $r.responses[0].result.inspection.persistentReusedSymbolScans -eq 2 -and $r.responses[0].result.persistentIndexBlake3 -eq $a.index.blake3) 'catalog to session'
    $m.contexts=@($a,$d);$m.known=@();$r=Catalog implicit-evict $m summary 2 context_catalog_eviction_required
    $m.evict=@('b-release');$r=Catalog explicit-evict $m;Assert ($r.data.counts.evicted -eq 1 -and $r.data.counts.unchanged -eq 2 -and (Test-Path "$Root/state/catalog-b-index.json")) 'nondeleting eviction'
    $m.contexts=@($a,$b,$d);$m.evict=@('b-release');$r=Catalog conflicting-evict $m summary 2 context_catalog_eviction
    $m.evict=@();$m.known=@([ordered]@{id='unknown';blake3=$a.index.blake3});$r=Catalog unknown-known $m summary 2 context_catalog_known
    $m.known=@();$m.contexts=@($a,$b,$d,[ordered]@{id='alias';selection=$a.selection;index=$a.index});$r=Catalog alias $m summary 2 context_catalog_alias
    Copy-Item "$Root/state/fresh-selection.json" "$Root/state/catalog-copy-selection.json";Copy-Item "$Root/state/fresh-index.json" "$Root/state/catalog-copy-index.json"
    $m.contexts=@($a,$b,$d,(Entry copy catalog-copy));$r=Catalog duplicate-context $m summary 2 context_catalog_duplicate_context
    $m.contexts=@($a,$b,$d);$m.prior=$null;$m.contexts[0].index.blake3='1'*64;$r=Catalog wrong-index $m summary 2 coordination_reference_changed
    Save state/catalog-initial-analysis.json ([ordered]@{format='wa19b-catalog-initial-v1';contexts=3;targets=2;configs=2;freshCatalog=$initial.data.catalogBlake3;fullBytes=$full.bytes;deltaBytes=$delta.bytes;summaryBytes=$summary.bytes;omittedBytes=$delta.data.knownIndexBytes;refusals=6;explicitEviction=$true;restart=$true})
}else{
    # After real header rebuild: old selected captures refuse, explicit replacement
    # with the newly generated index and removal of stale other contexts succeeds.
    $a=Entry a-release fresh;$b=Entry b-release catalog-b;$d=Entry a-debug bridge-debug
    $m=[ordered]@{format='context-catalog-selection-v1';workspace=$workspace;prior=(Ref state/catalog-initial.json);contexts=@($a,$b,$d);evict=@();known=@()}
    $r=Catalog stale $m summary 2 persistent_index_capture_changed
    $new=Entry a-release delta;$m.contexts=@($new);$m.evict=@('a-debug','b-release');$m.known=@([ordered]@{id='a-release';blake3=$a.index.blake3})
    $r=Catalog replaced $m;Assert ($r.data.counts.replaced -eq 1 -and $r.data.counts.evicted -eq 2 -and $r.data.counts.knownMatched -eq 0 -and $r.data.payloads[0].content -ceq [IO.File]::ReadAllText("$Root/state/delta-index.json")) 'replacement delta'
    $m.prior=Ref state/catalog-replaced.json;$m.evict=@();$m.known=@([ordered]@{id='a-release';blake3=$new.index.blake3})
    $resume=Catalog changed-resume $m;Assert ($resume.data.counts.unchanged -eq 1 -and $resume.data.counts.knownMatched -eq 1 -and $resume.data.catalogBlake3 -eq $r.data.catalogBlake3) 'replacement restart'
    Save state/catalog-changed-analysis.json ([ordered]@{format='wa19b-catalog-changed-v1';refusals=1;replaced=1;evicted=2;newCatalog=$r.data.catalogBlake3;newIndex=$new.index.blake3;restartMatched=$true;oldPayloadsPreserved=(Test-Path "$Root/state/catalog-b-index.json")})
}
'WA19b catalog phase passed'
