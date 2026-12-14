param([Parameter(Mandatory=$true)][string]$Recovery,[Parameter(Mandatory=$true)][string]$Cli)
$ErrorActionPreference='Stop'
$base=Join-Path $env:TEMP ('bf-profile-'+[Guid]::NewGuid().ToString('N'))
$registry="$base/registry";$project="$base/project";$enc=[Text.UTF8Encoding]::new($false)
New-Item -ItemType Directory "$registry/state","$registry/tools","$project/src","$project/out"|Out-Null
"profileFixture=$($base.Replace('\','/'))"
function A($c,$m){if(!$c){throw $m}}
function Raw($w,$p,$s){[IO.File]::WriteAllText("$w/$p",[string]$s,$enc)}
function Hash($w,$p){$r=& $Cli stat --workspace $w --path $p --hash --json|ConvertFrom-Json;A ($LASTEXITCODE -eq 0 -and $r.file.blake3) "hash $p";$r.file.blake3}
function Ref($w,$p){[ordered]@{path=$p;blake3=(Hash $w $p)}}
function Save($w,$p,$j){Raw $w $p ($j|ConvertTo-Json -Depth 15 -Compress)}
function Clone($j){$j|ConvertTo-Json -Depth 15 -Compress|ConvertFrom-Json}
$project=(Resolve-Path $project).Path;$registry=(Resolve-Path $registry).Path;$key=$project.Replace('\','/').ToLowerInvariant()
Raw $project CMakeLists.txt 'project(Fixture LANGUAGES CXX)'
Raw $project src/CMakeLists.txt 'add_library(Fixture INTERFACE)'
$cache="CMAKE_HOME_DIRECTORY:INTERNAL=$key`nCMAKE_GENERATOR:INTERNAL=Visual Studio 17 2022`nCMAKE_CONFIGURATION_TYPES:STRING=Debug;Release`nBUILD_TESTING:BOOL=OFF`n"
Raw $project out/CMakeCache.txt $cache
Copy-Item -LiteralPath $Cli -Destination "$registry/tools/BootstrapForgeCLI.exe"
$anchors=@((Ref $project CMakeLists.txt),(Ref $project src/CMakeLists.txt))
$tool=Ref $registry tools/BootstrapForgeCLI.exe
$rows=@(foreach($a in $anchors){[ordered]@{path=$a.path;blake3=$a.blake3;sizeBytes=(Get-Item "$project/$($a.path)").Length}})
function Arm($calls,$wall){[ordered]@{calls=$calls;wallMs=$wall;nativeMs=10;visibleCodeUnits=100;files=$rows}}
$pairs=@(for($i=0;$i -lt 3;$i++){[ordered]@{pair=$i;first=$(if($i%2){'batch'}else{'serial'});serial=(Arm 2 100);batch=(Arm 1 70)}})
$measurement=[ordered]@{format='project-workflow-paired-observation-v1';workspace=$key;toolBlake3=$tool.blake3;scope='caller_connector_wall_and_native_cli_wall';pairs=$pairs}
Save $registry state/measurement.json $measurement
$profile=[ordered]@{format='project-workflow-profile-v1';workspace=$key;project='Fixture';configuration='Release';anchors=$anchors;buildCache=(Ref $project out/CMakeCache.txt);tool=$tool;measurement=(Ref $registry state/measurement.json)}
function Run($name,$p,$code=0,$reason='',$workspace=$project,$wrongHash=$null){
 $path="state/$name-profile.json";Save $registry $path $p;$digest=Hash $registry $path;if($wrongHash){$digest=$wrongHash}
 $raw=[string](& $Recovery --inspect-project-profile $path --workspace $registry --expect-blake3 $digest --project-workspace $workspace);$rc=$LASTEXITCODE;Raw $registry "state/$name-result.json" $raw;$r=$raw|ConvertFrom-Json
 A ($rc -eq $code) "profile $name expected=$code got=$rc $raw"
 if($reason){A ($r.reason -eq $reason) "profile $name reason $($r.reason) expected $reason"}
 if(!$code){A ($r.status -eq 'profile_observed' -and !$r.workspaceChanged -and !$r.productionPolicyChanged -and !$r.executionAuthorized -and !$r.approvalAuthority -and !$r.freshMeasurementExecuted -and !$r.measurementClaimsAuthenticated -and !$r.buildTreeQualified -and $r.requiresFullQualification) 'read-only flags'}
 $r
}
$r=Run valid $profile;A ($r.recommendation -eq 'coalesce_selected_read_only_inspections' -and $r.improvementPercent -eq 30 -and !$r.buildTesting) 'recommendation'
$r=Run cross-workspace $profile 2 profile_workspace_or_configuration $registry
$r=Run wrong-selection $profile 2 checkpoint_reference_changed $project ('1'*64)
$p=Clone $profile;$p.anchors[1]=$p.anchors[0];$r=Run duplicate $p 2 profile_duplicate_anchor
$p=Clone $profile;$p.anchors[0].blake3='1'*64;$r=Run stale-anchor $p 2 checkpoint_reference_changed
$p=Clone $profile;$p.tool.blake3='1'*64;$r=Run stale-tool $p 2 profile_tool_changed
$p=Clone $profile;$p.measurement.blake3='1'*64;$r=Run stale-measurement $p 2 checkpoint_reference_changed
$p=Clone $profile;$p.buildCache.blake3='1'*64;$r=Run stale-cache $p 2 profile_cache_changed
Raw $project out/CMakeCache.txt ($cache.Replace($key,$registry.Replace('\','/').ToLowerInvariant()))
$p=Clone $profile;$p.buildCache=Ref $project out/CMakeCache.txt;$r=Run foreign-cache $p 2 profile_cache_workspace
Raw $project out/CMakeCache.txt ($cache.Replace('Debug;Release','Debug'))
$p=Clone $profile;$p.buildCache=Ref $project out/CMakeCache.txt;$r=Run missing-config $p 2 profile_cache_configuration
Raw $project out/CMakeCache.txt $cache
function TestMeasurement($name,$m,$code=0,$reason=''){
 $path="state/$name-measurement.json";Save $registry $path $m;$p=Clone $profile;$p.measurement=Ref $registry $path;Run $name $p $code $reason
}
$m=Clone $measurement;$m.pairs[0].first='batch';$r=TestMeasurement wrong-order $m 2 profile_pair_order
$m=Clone $measurement;$m.pairs[0].batch.files[0].sizeBytes++;$r=TestMeasurement unequal-row $m 2 profile_pair_equivalence
$m=Clone $measurement;$m.pairs[0].batch.wallMs=0;$r=TestMeasurement invalid-timing $m 2 profile_measurement_range
$m=Clone $measurement;foreach($p in $m.pairs){$p.batch.wallMs=95};$r=TestMeasurement below-gate $m;A ($r.recommendation -eq 'retain_direct_inspection' -and $r.batchWins -eq 3) 'below threshold fallback'
$m=Clone $measurement;$m.pairs[0].batch.wallMs=110;$r=TestMeasurement inconsistent $m;A ($r.recommendation -eq 'retain_direct_inspection' -and $r.batchWins -eq 2) 'inconsistent fallback'
A ((Hash $project CMakeLists.txt) -eq $anchors[0].blake3 -and (Hash $project src/CMakeLists.txt) -eq $anchors[1].blake3 -and (Hash $project out/CMakeCache.txt) -eq $profile.buildCache.blake3 -and (Hash $registry $tool.path) -eq $tool.blake3) 'source/tool unchanged'
'WA26 project profile fixture passed: 1 recommendation, 2 fallbacks, 12 refusals; synthetic timings only.'
