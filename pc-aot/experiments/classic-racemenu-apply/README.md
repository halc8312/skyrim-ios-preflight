# RaceMenu LE Nose Height preset application

RaceMenu LE 3.4.5 stores the stock facial slider values in
`morphs.default.morphs`. Its source maps Nose Height to
`kMorph_NoseDownUp`, stock morph index 1. The experiment applies that
one value through Skyrim's existing continuous-slider path. [RaceMenu serializer](https://github.com/expired6978/SKSEPlugins/blob/ea858fd0716a60c45fd572b558edd67da97fd132/skse/chargen/MorphHandler.cpp) ﾂｷ [RaceMenu stock slider mapping](https://github.com/expired6978/SKSEPlugins/blob/ea858fd0716a60c45fd572b558edd67da97fd132/skse/chargen/ScaleformFunctions.cpp)

The pinned LE 1.9.32 lift calls the slider setup routine `f_882290` from
the character menu update at return address `0x8859B4`, after its
FaceGen readiness check. The descriptor built from the localized
`sRSMNoseHeight` setting has continuous type 2 and stock morph index 1.
The stage verifies the two generated unit hashes and the relevant call
and field-read anchors. At the stock slider loop it accepts only that
descriptor and the current player's actor base. It substitutes the
validated value in the original frame's local slider argument, before
the existing UI and engine code use it. The stock setup and
`f_87F6E0` calls remain in place, including the other unmodified uses of
the character menu constructor.

The one-shot policy is called on the menu owner thread. The producer
binds a parsed preset to both the active profile and menu generations,
the menu, the preview actor and its base. The consumer supplies the live
scope and range when the reviewed descriptor is found. A different
generation, preview target or nonfinite and out-of-range value leaves
the engine argument untouched.

## Tests

From this directory, run `python3 -B -m unittest -v test_racemenu_apply`.
`SKYRIM_TEST_SANITIZERS=1` enables address and undefined-behavior
sanitizers. The optional `SKYRIM_TEST_OWNED_CLASSIC_LIFT` supplies the
pinned generation directory with `gen` and `source/runtime` inside.
The owned-source test syntax-checks the staged unit and confirms a
byte-for-byte restoration of its original contents. Authored fixtures
exercise one-shot admission and the injected argument substitution
through the original caller and descriptor conditions.

## App and iPhone verification

A private guest built with `--mod-hooks chargen_slider` exposes the
opt-in application callbacks. In its package detail screen, an enabled
RaceMenu preset can be queued for the profile selected in Settings.
The app validates and hashes the bounded file before saving a request
and repeats this check against the running profile on launch. Only the
guest's menu callback may claim the request. The stage verifies the
current player's actor base again before the stock slider call. It
acknowledges the request after the original setter writes the exact
value into the same TESNPC and the stock `MarkChanged(0x800)` accepts
that record. The app clears only that request on the main thread.
Saving in-game and reloading are separate confirmations.

The iPhone test must show that a stock Nose Height value changes in
the menu, follows the expected face animation, persists after saving
and reloading a copied character, and remains unchanged in another
profile. Other RaceMenu sliders and extension data still need their
own review.

Enhanced Character Edit's numbered slot is already imported into
`CME_save`. In the owned ECE 1.59 archive, the human-race INI specifies ID
12, type 200 and the left/right NoseDown and NoseUp morphs. Its LE DLL
normalizes the INI type to continuous morph type 0 with option flags
3. The default descriptor is -1 to +1. The slot writer formats its
stored binary64 value directly as decimal. The reader multiplies a
legacy ID 12 row by 1.5 unless it has already seen the version 2.0
marker. The menu uses the parsed position and clamps it to the active
slider range. ECE's optional SliderScale changes that range.
[ECE author documentation](https://tktk1.net/skyrim/mymod/enhancedcharacteredit/)

The pinned stock descriptor also starts at -1 to +1. Its FaceGen
option 1 selects NoseDown for negative values and NoseUp for positive
values. The ECE configuration can select and merge multiple TRI
sources for the same named morph. The pinned ECE implementation selects
NoseDown for a negative coefficient and NoseUp for a positive one,
then uses the absolute value as the weight. The standalone slot conversion
uses the same signed coefficient for stock option 1 with the audited
default range. A same-character export pair remains useful for comparing
rendered faces on device and verifying the active race and head parts.

The optional host audit in `tests/test_mod_ece_slot.py` checks the exact
owner DLL without executing it. Set `SKYRIM_TEST_ECE_CME_LIBRARY` to
the unmodified LE DLL and use GNU objdump. For the other checks, set
`SKYRIM_TEST_ECE_RELEASE_MENU` to the shipped `racesex_menu.gfx`,
`SKYRIM_TEST_ECE_RELEASE_PRESETS` to the shipped Presets directory,
and `SKYRIM_TEST_OWNED_CLASSIC_LIFT` to the reviewed stock generation.

The profile check verifies the actual loose winners in a held, already-deployed
Data view. It checks the exact default `FemaleHeadCharGen.tri`, the two
race and slider INIs, and all five referenced female TRI inputs. An alternate
winner, an extra top-level CME INI (such as `SliderScale.ini`), an ambiguous
path or a symlink makes the check fail. Only the file digests and sizes are
committed. Set `SKYRIM_TEST_ECE_DEFAULT_DATA` to private Data contents from
the released `00 Main` package to run the hosted test against actual bytes.

The owned LE base game associates `NordRace` with `FemaleHeadNord` and the
`Actors/Character/Character Assets/FemaleHeadCharGen.tri` chargen path. The
standard ECE plugin retains that head part and the default package replaces
the same loose path. Its NoseDown and NoseUp records equal those in the
ECE base female TRI. They differ slightly from the stock LE records in
606 and 902 components, respectively, with a maximum difference below
2.35e-5 TRI units. Exact matches require the selected ECE asset.

The `# character race: …` slot line is display text. It has no authenticated
race FormID or sex. The slot parser returns the raw value, and the file check
does not inspect the running character or resolve the engine's resource
winner. Application still requires validation of that receiver and resource,
and a comparison using two actual exports.

A separate hosted test uses the real launch-view overlay and the staged
Skydream Kernel32 file shims. It reads the winning loose TRI by the
Data-rooted form of the FaceGen resource name and checks the full file
digest. Reversing package priority changes the returned bytes without
altering the original game directory. The fixture runs beneath the game's
resource layer. The in-game choice between the loose file and BSA remains
to be observed.

### FaceGen source diagnostics

A private Classic guest can include `ece_tri_observe` in its
`--mod-hooks` list. On a pinned detailed-diagnostics launch, the app
requires the published active profile to list the ECE plugin and the
deployed Data to pass the default ECE 1.59 winner check. The check holds
the same read-only loose file descriptor that passed the digest check.

The pinned `BSResourceFaceGenBinaryFile` vtable maps the loader to
`f_59F270`. The observer takes the exact path passed to the original
`f_A3F810` call and uses the stream from that call's output slot. It
scopes the stock `f_59EF90` parser and observes its original return.
For the loose resource stream, a positive read must come from the
reviewed `f_A58110` import and use the same stream's Win32 handle.
The prepared Skydream shim checks the descriptor against the audited
loose winner's inode and metadata after the original read. Archive
member streams constructed by `f_A3B2D0` and `f_A3B700` are classified
from their own type, independent of whether an archive was opened in
this frame. Other stream types or missing backing read evidence are
classified as unknown.

The numeric record is `IOS_ECE_TRI schema=1 source=N parsed=N`. Source 1
is the audited loose winner, 2 is a reviewed archive stream, and 0 is
unknown. Parsed 1 is success from the original parser. Each combination
is logged once per launch. A failed parse uses source 0. No file names,
addresses or character details are exported. An already cached resource
may bypass this parser, so use a fresh launch for a device check.
The test exercises the exact staged code and the prepared file wrappers
against authored guest objects. A first real-device observation and an
ECE-to-stock morph comparison still need to be made.

### Native Nose Height save round trip

With `SKYRIM_TEST_OWNED_CLASSIC_LIFT` set, `test_racemenu_apply` runs the
reviewed stock setter and the FaceMorphs slices of the stock NPC writer
and reader. The fixture skips the preceding head fields and subsequent
skin fields. Byte transfer callbacks connect the original presence,
counts and value loops to a test stream. After erasing the source
morphs, it checks the exact Nose Height bits in a different NPC, together
with nearby defaults and presets. It also checks the change bit on both
sides and the absent record for a null or default FaceMorphs pointer.

The same check reads an authored ECE slot through the app's coefficient
converter. With `SKYRIM_TEST_ECE_RELEASE_PRESETS` set, it also reads
the three Nord and ygNord presets used by `test_mod_ece_slot`. This
tests persistence of their converted number. It does not validate the
character's race, head selection or other fields of the preset.

This test covers the FaceMorphs subrecord. Save completion and visible
appearance after reloading still require the full game.

### Female Nord nose diagnostics

The optional hosted witness stages only the same reviewed original-body lift
used in the other Classic experiments. It sees the menu through the
engine's retained `RaceSexMenu` frame dispatch before the stock slider
callback. It checks that the live preview is the player's NPC base, the
base has female sex and NordRace, the actor's effective race agrees, and
the female race entry selected by the menu agrees. It observes the
existing stock Nose Height call without changing its value.

The witness then follows the face node returned by the original player
method and the retained geometry selected by the stock head-part lookup.
It accepts the expected female Nord head part only. It observes the
actual TRI pathname chosen by the head part, and counts a named NoseUp
or NoseDown record when the stock morph lookup returns one for that
geometry. The report contains booleans only. An instance or resource
address stays inside the synchronous menu scope.

The temporary object used by the TRI parser is separate from the actual
TRI that the morph code uses. For the reviewed direct-parser route,
`f_5A0710` turns a successful parse into a resource entry with
`f_5A0550`. The witness requires an independently audited source receipt
for that invocation, the new entry's original runtime TRI, the same
entry returned by the stock resource lookup, and that same runtime TRI
given to the morph code. Loss of the entry, a cached lookup, or lack of
a source receipt leaves fresh source unproved. The alternate parser
route remains unverified.

With the owned generation set in `SKYRIM_TEST_OWNED_CLASSIC_LIFT`, run
`python3 -B -m unittest -v test_ece_nose_witness` from this directory.
The test syntax-checks all staged units and runs the fixed lookup and
parser wrappers and named morph selector with authored backing records.
The hosted fixture supplies the source receipt. The app uses the same
witness with `ece_nose_observe` and `ece_tri_observe` both compiled, the
existing detailed-diagnostics and ECE profile checks passed, and preset
substitution disabled. It verifies that the original file read in the
same parse used the already-audited loose winner. Idle menu frames leave
the attempt budget untouched. At most 64 stock Nose Height scope attempts
are observed per launch, with one line per observed combination.

The record is `IOS_ECE_NOSE schema=1 female_nord=N head=N geometry=N path=N
fresh=N record=N`, with six Boolean fields. A cached lookup or separate
successful resource log can leave provenance unknown. First real-device
observations are still needed. The witness leaves preset and game state
untouched.

The hosted lookup-only test runs the reviewed `f_5A5B70` prefix up to the
lookup return. It runs the original `f_5A7570` selector for both nose names
while the entry is retained, then takes the original decrement and cleanup
branch. It compares the authored geometry bytes before and after. A last
reference expires the receipt before storage reuse. A separate test keeps
the cache reference and expires the observation at scope exit.

With `SKYRIM_TEST_ECE_DEFAULT_DATA` set, the test hashes and reads the owner's
default ECE female head TRI. It exercises the two actual morph ordinals and
the vertex count in the authored runtime table, using the original game
selector. The resource loader and backing runtime objects are hosted test
doubles. This verifies the selector and lookup lifetime separately from
the live FaceGen resource cache. Applying a slot still requires a live
preflight that covers the current geometry and selected resources for all
relevant head parts before the stock slider changes them.

The layout diagnostic runs after the stock visitor has chosen the default
or override part list and before its first part application. It qualifies
the same preview actor, base and face as the surrounding nose event. The
read-only traversal mirrors the supported stock NiNode and leaf name
lookup and geometry cast. It considers only head parts with nonempty model
and TRI paths, verifies each participating shape and vertex count, and
refuses unknown dispatch, duplicate shapes, inconsistent parent links or
an incomplete traversal. The bounds are 32 parts, 32 levels and 256 child
slots across one layout. The fixture compares the selected geometry and
path against the original lookup helpers and runs the in-game callback
placement in the original default and override visitors with authored
scene objects.

`IOS_ECE_LAYOUT schema=1 complete=1` means all participating shapes in the
selected list could be read in that scope. It carries no paths, addresses
or character data. It neither loads a TRI nor proves a cached TRI's source
or retention. An all-part retained resource check remains necessary before
applying the selected slot.

For the audited default female head, the Direct TRI parser can also
establish provenance before the character menu is open. The host joins
the expected loose file read to a successful parse and the original
constructor using a one-use receipt. A bounded process-local table
records the resulting entry and compiled TRI pair. The stock constructor
and teardown invalidate that entry before changing its contents. The
host checks the pair only at the stock lookup return while the original
caller already owns a reference and reports it only if the original
morph selector uses the same TRI. No guest reference or cache entry is
created or kept by the observer.

For a non-fresh selection, `IOS_ECE_CACHE schema=1 verified=1` means the
selected audited TRI was already loaded with matching provenance.
Untracked, retired or reused entries and a modified winner fail that
check. The production-host fixture exercises the existing ReadFile shim
as well as the one-use receipt, lifetime check and mismatched-pair
refusal. Establishing provenance for the other head parts and holding
their resources together for preset application remain separate.

### ECE all-head preflight fixture

Run `test_ece_head_preflight` with the same private lift and optional owned
ECE Data directory. The fixture feeds authored slot values through the
app's slot parser and the fixed stock Nose Height routine. A positive to
negative change removes NoseUp before applying NoseDown. The reverse
removes NoseDown before applying NoseUp. The original visitor walks both
normal and override head lists. The original TRI selector verifies the
exact requested record at each visit. With the owned ECE Data, the head
fixture uses the audited TRI's vertex count and actual record ordinals.

The first pass intercepts the per-part apply call and skips the two
persistence stores. A stale geometry receipt, wrong vertex count, unknown
source, or a missing last record prevents the entire second pass. The test
checks all geometry buffers, the FaceMorphs record, and the menu value for
changes before the second pass and on refusal. On success, the second pass
applies changes to authored geometry and runs the original FaceMorphs and
menu value stores.

The fixture supplies geometry and resource identities at the part call.
The real `f_5A4070` can replace cached state in `f_5A3F20` before it
selects a TRI record. The experiment below holds references and checks
the resulting vertex arrays as well.

### ECE 1.59 preset browser and stock nose edit

In the development app, open Settings → MOD → MOD features →
Enhanced Character Edit. Numbered slots belong to the selected profile.
The ten known bundled names are read from the deployed
`Data/meshes/CharacterMakingExtender/Presets` only for the active
profile. A higher-priority package can replace a file there. Neither a
filename nor a comment establishes the identity of the character.
Opening the list never queues an edit, installs a DLL or creates a slot.

The separate PC experiment covers only the standard female Nord nose.
The request expires when the profile, menu, actor, descriptor, part list,
starting value, save service or owner thread changes. Cancellation
consumes the request before dispatch. The owner must keep the live scene
and selection stable throughout the call.

- Check each selected loose TRI through its file read, successful parse
  and cache entry construction. Match the ordinary record table for the
  head, brows and either scar. Eyes and mouth can lack both nose morphs
  only when the verified table confirms their absence.
- Retain the shape, base morph buffer and TRI until the final check.
  Copy positions under short, ordered try-locks. Run the stock slider
  outside the locks because its resource lookups may block.
- Rehearse dense and compressed displacements in private buffers.
  Require a visible head displacement and recheck the selected data
  before dispatch. Compare both scalar stores and every resulting base
  vertex. A mismatch after the call is unconfirmed. Reversing a slider
  can leave rounding differences, so there is no automatic undo or retry.

Run from this directory with the private lift, default Data and released
presets described above. The tests create temporary files under
`pc-aot/private`. Without private inputs only the authored cases run.

```sh
python3 -B -m unittest -v test_ece_geometry_lease test_ece_tri_lease \
    test_ece_nose_edit test_ece_nose_vertices test_racemenu_apply
```

The vertex fixture runs the stock slider, finish and NPC change checks.
It captures the flags at the change-map boundary and passes them to the
stock FaceMorphs writer and reader. For three released presets it replays
the restored coefficient on each clean shape. It supplies the scene,
change map, byte stream and actor refresh. A missing save service or
suppression by the thread, service or NPC prevents the change notification
even though the actor refresh still runs.

The Classic Lab 59 trial links the edit entry point through an optional
guest ABI group. A selected, disposable profile must own the active
session. The user confirms one preset on a female Nord in character
creation. The guest checks the source digest, session, slider, geometry,
UI update, accepted NPC change and actor refresh. Partial updates leave
a durable marker. The next launch selects the original profile. Ordinary
profiles cannot request edits. The simulator exercises the host controls
using a fixture. On-screen game appearance, menu cancellation after an
edit and a full game save and reload still require a device comparison.

The preset details can show all 18 stock morph coefficients.
`test_mod_ece_face_preview` checks the pinned original option table and
the ECE package when owner inputs are set. `test_ece_nose_length` checks
the second stock option separately on PC. Classic Lab 59 has the original
single-field hook. A newly staged guest negotiates stock-face edits with
the host and supports up to 18 fields on the same female Nord trial.

The stock-face path resolves each selected field by the original slider
type and FaceMorphs index, in FaceMorphs order. Before calling any
setter, it validates all selected rows and source records and computes
the entire expected result from the current face buffers. A preset
updates only fields present in that file. The original slider, movie
update, face-change flag and actor refresh handle the actual edit. The
durable trial marker covers the entire operation. A failed partial
application quarantines the copied profile.

To try a character from an existing game, copy its save through the
MOD save screen to the ECE test profile and load the copy. Use the game
console to enter `showracemenu`, close the console, and keep the current
race and sex. Apply a preset from Settings → MOD → MOD features →
Enhanced Character Edit. After confirming the appearance in the game,
save to a new slot in the test profile and reload it. The touch keyboard
uses the base game's backtick key binding. Opening the console, when a
save has already loaded, and observing the edit after a full save and
reload are still iPhone test cases. Each game load retires the previous
confirmation, even when the profile and memory addresses are reused.

Two additional private-input comparisons run from this directory:
`test_ece_face_displacement` reads the 18 signed stock fields on the six
default female Nord parts, including real one-sided entries, compression
and the FaceMorphs save subrecord. `test_ece_extra_preview` checks the
author's default human INI, source selection, mesh topology and a unique
pair of CME morphs. Its subset mode composes selected IDs in increasing order,
counts unsupported entries, and publishes results only if all chosen rows validate.
This is a mathematical preview on the default female head. The tool computes positions in private buffers;
it neither executes the ECE DLL nor writes to a game object. Source data
is supplied by the owner. No vertices, TRI files or presets are bundled.

For ordinary stock sliders the PC prediction distinguishes a confirmed
missing sign in a fully read part from an unresolved lookup. Six of the
108 part/slider pairs in the supplied female head set have only one
direction. The model skips that missing direction and still checks each
component against the stock setter when a change crosses zero. A broken
second record after a successful first step leaves all output untouched.
The live Nose Height entry point keeps its existing two-sign check.

The extended preview covers 67 pairs from the default CME, ECE and RANs
heads, including a pair split across two sources. Across ten bundled
presets, those pairs account for 69 of 478 nonzero entries. Entries from
the stock system, other slider types, ambiguous IDs or absent records are
counted separately. The preview requires corresponding indices and triangle
order before transferring displacements from an alternate source. It does
not transfer the other head's base positions or UVs. Passing this
comparison does not verify a game's actor, race or evaluation order.

### Inspecting complete LE saves on the owner PC

`python3 -B ece_ess_face.py BEFORE.ess AFTER.ess --expected VALUE` opens
explicitly selected copies read-only. Its JSON reports whether the Nose Height
bits changed, whether they match the optional normalized value, and counts changes
to other stock options or presets. It does not disclose names or coefficients.
Exit 0 requires two readable player face records (and a match when requested).
An unchanged value can match. Exit 1 means absent data or a different value.
Exit 2 means invalid, unsupported or unavailable input. Use saves from the same
character yourself. The tool cannot establish their shared history.

Use `--preset SELECTED.slot` in place of `--expected` to compare the
Nose Height to the original preset without transcribing a rounded number
from the screen. The checker reads that single local file and uses the
legacy scale or version 2 rule in effect at the Nose Height row. It
checks all ten supplied presets against the app reader in the owner
test. It prints neither the preset's contents nor a file path.

`python3 -B ece_ess_face.py SAVE.ess --export-slot _1_commonTriRaces.slot`
writes a new numbered preset with the 18 standard human face slider values
recorded in the save. Choose an unused destination. Rounding follows the
six-decimal ECE format. Hair, part choices, custom sliders and vertex edits
belong to other data. To check selected standard rows against a save, use
`python3 -B ece_ess_face.py SAVE.ess --stock-preset SELECTED.slot`. Adding a
second save also checks the other morphs and part choices for changes.

In the iOS MOD settings, the active profile's ECE screen can create the same
export from a selected save. Editing an existing bundled or numbered preset
preserves every unedited row and publishes to the first unused slot in that
profile. A front and side preview uses the authenticated ECE 1.59 standard
female Nord head and its slider settings from the active Data view.

The file table and NPC change-form layout were checked against the
[FallrimTools LE reader](https://github.com/mdfairch/FallrimTools/blob/61bb57d895f023617cb55045a4907849fd1ff566/src/main/java/resaver/ess/ChangeFormNPC.java)
and the fixed game. The parser only accepts classic version 9, form 74, player
base 7, the known flags and an exact 19-option / four-preset record. It
validates indices, sizes and zlib boundaries; it does not scan for a byte
pattern when a record is missing. `SKYRIM_TEST_ECE_ESS_LIST` can point the
existing owned-lift replay test to a private newline-separated list of copied
saves. The fixture feeds their exact morph bytes to the reviewed stock reader
and verifies all 23 words and the original bytes from the stock writer. This
exercises the FaceMorphs subrecord, not a complete game session or iPhone load.

### Vertex edits in numbered and bundled slots

`ece_slot_vertices` decodes the ECE 1.59 default human menu's vertex
offsets into signed XYZ hundredths on the PC. It keeps the picker's list
position separate from the actual mesh vertex ID. The two supplied model
lists have different orderings. A declaration of 898 or 996 vertices does
not establish the actor, race or identity of a loaded mesh. Unknown model
sizes, unknown negative IDs and duplicate or malformed entries do not
produce a partial result. The reader does not open the game or modify a mesh.

`test_ece_slot_vertices` exercises authored slots, the two editable vertex
lists, the 1.59 menu and the owner's presets. One of the ten bundled slots
has 147 nonzero offsets for the 898-vertex layout. None of those offsets
are applied to the 996-vertex female Nord trial.

With the owner's 1.59 archive supplied via `SKYRIM_TEST_ECE_ARCHIVE`,
the test resolves the optional male ygNord head named by its ESP. It checks
all 1,694 oriented triangles against the chargen TRI, then projects the
offsets onto each mesh in memory using its own starting positions.
Exactly 147 vertices move on each model. The other 751 are unchanged.
The model is optional and is not installed by the test.

When the owner sends diagnostics, `IOS_ECE_EDIT` carries only a terminal
status. 6 means the guest accepted and verified the change, 7 means the
value already matched, and 8–12 cover refusal, cancellation, timeout,
collision or retirement. 13–14 indicate an unconfirmed change or cleanup
failure. The record contains no filename, character value, guest address,
profile ID or save data. A successful record does not prove what appeared
on the display or what a real save restored.

### Original Argonian and Khajiit heads

The owned-input test `test_original_beast_heads_stock_slider_and_save`
uses `SKYRIM_TEST_SKYRIM_ESM`, its sibling `Skyrim - Meshes.bsa`,
`SKYRIM_TEST_ECE_DEFAULT_DATA` and `SKYRIM_TEST_OWNED_CLASSIC_LIFT`.
It resolves the two races' male and female head parts from the master,
authenticates all eight NIF/TRI files, checks their oriented triangles,
and matches ECE's 18 signed rows to the original game's key pairs. The
original slider and vertex functions move vertices for all 36 directions
on each head using both ordinary and compressed records. From an original
NPC face of each race and sex, two opposite combinations of 18 coefficients
also pass the FaceMorphs save/read fixture.

The live trial still refuses these four recipients. Their heads use
1,219–1,356 vertices and the original game reads the CharGen files from
the meshes BSA. The installed ECE trial authenticates a loose file opened
by the guest; the archive stream identity, additional attached face parts,
and real player save/reload require separate checks.

The `test_beast_archive_open` experiment verifies the female Argonian
CharGen member using the original Classic compressed stream's Open function
and the owner's original meshes BSA. It runs the original buffered reader,
refill and range-selection functions as well as Open. At the raw file
boundary its hosted device retains the descriptor that fills the buffer.
At the memory-copy boundary the fixture recovers the actual header offset
from that fill and the selected byte range. The matcher compares
that descriptor with the archive selected by the profile resolver, checks
the full canonical path, physical start, compression, expanded size and
SHA-256, and rejects overlapping entries, ambiguous names and file changes.
The male Argonian entry has the same expanded size and fails this check.

On the PC fixture's 4 KiB buffer, two consecutive opens of the original
female entry take one physical read. Moving between the two original heads
takes two and replaces the previous fill. Two authored entries with identical
payloads in a single block are distinguished by their offsets. The fixture
also refuses a buffer after its receipt is lost, and an identically named,
byte-identical foreign archive even if the device now points at the expected
file. This covers headers wholly within one witnessed fill. The installed
guest does not report the fill or the subsequent copy.

The experiment supplies the file backend and entry metadata. The iPhone
runtime still needs a witnessed association between the live guest stream
and its backing descriptor, including buffered or prefetched reads, before
it can use this evidence during character editing. Another open by filename
or a matching length alone cannot supply that association.

### What to observe on the device

The current `IOS_ECE_TRI` record distinguishes archive, loose and unknown
sources. Its read ticket reaches the Win32 file shim only for a qualified
loose stream. Multiple game file handles can share a cached archive file
descriptor while maintaining different read positions. The original archive
Open can read the size header before face parsing starts, and the backing
reader can satisfy the request from an existing buffer. An earlier archive
open, including one on the same thread, cannot identify the selected member.

With the existing ECE observer configured, turn on **Detailed diagnostics**
and fully restart. In a copied profile use the normal character editor,
select a female Argonian and move the standard nose-height slider. Send
diagnostics after the first use. Reopen the editor in the same launch and
repeat. To compare an installed loose replacement, repeat after a restart
in a separate copied profile with that replacement enabled.

`IOS_ECE_ARGONIAN schema=1` reports what happened between head lookup and
return for that player's original head part. `stream=archive` or `loose`
identifies the type passed to the parser on the same thread. `other`
includes wrapped streams. `none` means no parser was observed on this
thread during the lookup, which can happen on cache reuse. `entry=1`
means the lookup returned an entry with a live TRI of the expected type.
The record does not identify the backing file, identify the winning mod,
or distinguish a disk read from the backing archive's internal buffer.
Each combination appears once per launch. A repeated identical observation
therefore adds no new line. Editing this head stays disabled.
The existing observer also has a per-launch limit on standard slider
attempts, so use a fresh launch when starting the comparison.

The two original FaceGen callers pass different values to the host. The
direct TRI observer passes the resolved stream. The nose loader passes the
address of the parser's stream slot. For this caller the host unwraps the
slot once. The loose-file witness checks it again at the synchronous file
read and before accepting the parse. The owned-input regression runs the
original loader and the parser up through its complete reader constructor,
and checks the actual stream passed to virtual Open.

A guest rebuilt with the reader notification can also report
`IOS_ECE_ARGONIAN_MEMBER schema=1 layout=unknown|different|matches`.
For this one compressed head, the host compares the reader's retained
stream and the caller's current slot, then checks the member start,
post-header cursor, and expanded size against the original English LE
archive. It checks that the parser returned success and the caller's
slot still holds the same stream at return. The original male entry has
the same expanded size and a different start. A match leaves the backing
file and bytes unverified.
A missing or changed reader leaves the layout unknown. Each outcome is
reported once per launch. A cache hit that skips parsing produces no
member record. Build 67's guest emits the stream and entry record above.
The additional notification requires a regenerated guest. It adds no
notifications to shared file Open, refill, or copy paths.

Proving the backing member in a future diagnostic build requires starting
at resource selection, before compressed Open, and stopping at cache
construction, rejection or timeout.

1. On the first opening after launch, pair the selected path, returned stream
   and retained archive owner through that specific Open. While the backing
   object is live, resolve its file handle to a held descriptor. Check file
   identity against the current profile winner and compare the entry range,
   compression, expanded length and digest with the existing matcher. For
   a buffered read, require the same backing identity and covered range.
   An unobserved link leaves the source unverified.
2. Close and reopen the editor in the same launch. On a cache hit, look for
   an earlier verified construction of the same live TRI and entry serial.
   Repeat with a copied profile containing a loose override. Check that
   retirement, profile changes and overrides invalidate the old association.
3. Report one bounded result per attempt, using a launch-local ordinal,
   source class, physical/buffered/cache path, match results for backing
   identity and member, and construction or retirement outcome. Keep paths,
   file handles, offsets, pointers, digests and character data out of logs.

These observations have not been captured on an iPhone. The existing
archive fixture cannot establish whether a particular device load was cold
or buffered, or which source populated a pre-existing cache entry.
