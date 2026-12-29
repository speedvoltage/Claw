[Setup]
AppId=Claw.Editor.x64
AppName=Claw
AppVersion={#Version}
AppPublisher=Peter Brev
VersionInfoVersion={#FileVersion}
VersionInfoProductVersion={#FileVersion}
VersionInfoProductTextVersion={#Version}
VersionInfoTextVersion={#FileVersion}
VersionInfoCopyright=Copyright (c) 2026 Peter Brev
AppVerName=Claw {#Version} (Build {#BuildNumber}, Revision {#Revision})
VersionInfoDescription=Claw Setup (Build {#BuildNumber}, Revision {#Revision})
SetupIconFile=..\..\claw.ico
SetupArchitecture=x64
ArchitecturesAllowed=x64os
ArchitecturesInstallIn64BitMode=x64os
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=commandline
UsePreviousPrivileges=no
UsePreviousAppDir=no
DefaultDirName={commonpf64}\claw
DisableDirPage=yes
DisableProgramGroupPage=yes
DisableWelcomePage=no
WizardStyle=classic light
WizardSizePercent=100
DisableReadyPage=yes
WizardImageFile=wizard.bmp
WizardSmallImageFile=header.bmp
WizardImageStretch=yes
WizardResizable=no
AllowCancelDuringInstall=no
CloseApplications=no
RestartApplications=no
Uninstallable=IsAdminInstallMode
CreateUninstallRegKey=IsAdminInstallMode
UninstallDisplayIcon={app}\Claw.exe
OutputBaseFilename=Claw-Setup-{#Version}-{#BuildNumber}-{#Revision}-x64
Compression=lzma2/fast
SolidCompression=yes


[LangOptions]
DialogFontName=Tahoma
DialogFontSize=8
DialogFontBaseScaleWidth=6
DialogFontBaseScaleHeight=13

[Messages]
SetupWindowTitle=Claw v{#Version} Setup
WelcomeLabel1=Welcome to Claw v{#Version}%nSetup
WelcomeLabel2=Setup will guide you through the installation of Claw v{#Version}.%n%nIt is recommended that you close Claw before starting Setup. This will allow Setup to update the program files without having to restart your computer.
ClickNext=Click Next to continue.
ExitSetupTitle=Claw v{#Version} Setup
ExitSetupMessage=Are you sure you want to quit Claw Setup?
BeveledLabel=Claw Level Editor
ButtonBack=< &Back
ButtonNext=&Next >
ButtonFinish=&Finish

[Files]
Source: "{#Stage}\setup_support.dll"; Flags: dontcopy
Source: "{#Stage}\files.txt"; Flags: dontcopy
Source: "{#Stage}\release\LICENSE"; Flags: dontcopy
Source: "{#Stage}\release\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs; Check: CopyHere; BeforeInstall: FileStarting
Source: "{#Stage}\files.txt"; DestDir: "{app}"; DestName: "claw.portable"; Flags: ignoreversion; Check: IsPortable; AfterInstall: VerifyCopy
Source: "{#Stage}\files.txt"; DestDir: "{app}"; DestName: "claw.install"; Flags: ignoreversion; Check: IsAdminInstallMode; AfterInstall: VerifyCopy

[Code]
const
    UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\Claw.Editor.x64_is1';
    RequiredSpace = {#RequiredBytes};
    MaxRelative = {#MaxRelative};

    Product = 'Claw v{#Version}';

var
    LicensePage, FolderPage, OptionsPage: TWizardPage;
    Portable, DesktopLink, MenuLink, Details, RunEditor: TNewCheckBox;
    Folder: TNewEdit;
    BrowseButton, ShowButton: TNewButton;
    Theme: TNewComboBox;
    FolderNote, Destination, RunNote, StatusText: TNewStaticText;
    Terms, FileLog: TNewMemo;
    Folders: array[0..1] of String;
    Desktop, Menu: array[0..1] of Boolean;
    Registered, Target, PreviousTarget, RequestPath: String;
    UserReady, Upgrade, ChoicesSaved, Existing, MachineBusy, MachineOnly: Boolean;
    SelectedMode: Integer;
    Payload: TArrayOfString;
    Receiver: HWND;

function InstallForAllUsers(Window: HWND; Setup, Dir: String; var Status: Integer; Progress: NativeInt): Integer;
    external 'InstallForAllUsers@files:setup_support.dll stdcall setuponly';
procedure NotifyProgress(Window: HWND; Index, Percent: Integer);
    external 'NotifyProgress@files:setup_support.dll stdcall setuponly';
function PrepareDirectory(Dir: String; Admin: LongBool): LongBool;
    external 'PrepareDirectory@files:setup_support.dll stdcall setuponly';
function SafeEntry(Dir, Relative: String; Admin: LongBool): LongBool;
    external 'SafeEntry@files:setup_support.dll stdcall setuponly';
function MoveFileEx(Existing, NewName: String; Flags: Cardinal): Boolean;
    external 'MoveFileExW@kernel32.dll stdcall';

function IsPortable: Boolean;
begin
    Result := not IsAdminInstallMode and not MachineOnly and (SelectedMode = 1);
end;

function CopyHere: Boolean;
begin
    Result := IsAdminInstallMode or IsPortable;
end;

function InitializeSetup: Boolean;
var
    Stage: String;
begin
    Stage := ExpandConstant('{param:Stage}');
    if IsAdminInstallMode then
        Result := IsAdmin and WizardSilent and (Stage = 'Machine')
    else
        Result := not WizardSilent and (Stage = '');

    if not Result then
    begin
        SuppressibleMsgBox('Start Claw Setup without command-line switches. ' +
            'For a portable copy you can also extract the Windows ZIP.', mbError, MB_OK, IDOK);
        exit;
    end;

    // Peter: Windows may already have elevated the interactive process. I keep
    // personal settings, shortcuts and editor launch out of that account.
    // https://jrsoftware.org/ishelp/topic_admininstallmode.htm
    MachineOnly := IsAdmin and not IsAdminInstallMode;

    if RegQueryStringValue(HKLM64, UninstallKey, 'InstallLocation', Registered) then
        Registered := RemoveBackslashUnlessRoot(Registered);
end;

function FinalPath(Value: String): String;
begin
    Result := Trim(Value);
    StringChangeEx(Result, '/', '\', True);
    while (Length(Result) > 3) and (Copy(Result, Length(Result), 1) = '\') do
        Delete(Result, Length(Result), 1);

    if (Result <> '') and (CompareText(ExtractFileName(Result), 'claw') <> 0) then
        Result := AddBackslash(Result) + 'claw';
end;

function ValidPath(Value: String): Boolean;
var
    I: Integer;
    Part, Stem: String;
begin
    Result := False;
    if (Length(Value) < 7) or (Length(Value) + MaxRelative >= 255) or
        (Pos(Uppercase(Value[1]), 'ABCDEFGHIJKLMNOPQRSTUVWXYZ') = 0) or
        (Copy(Value, 2, 2) <> ':\') or (FinalPath(Value) <> Value) then exit;

    Part := '';
    for I := 4 to Length(Value) do
    begin
        if Value[I] = '\' then
        begin
            if (Part = '') or (Trim(Part) <> Part) or (Part[Length(Part)] = '.') then exit;
            Stem := Uppercase(Copy(Part, 1, Pos('.', Part + '.') - 1));
            if (Stem = 'CON') or (Stem = 'PRN') or (Stem = 'AUX') or (Stem = 'NUL') or
               ((Length(Stem) = 4) and ((Copy(Stem, 1, 3) = 'COM') or (Copy(Stem, 1, 3) = 'LPT')) and
                (Pos(Stem[4], '123456789') <> 0)) then exit;
            Part := '';
        end
        else
        begin
            if Ord(Value[I]) < 32 then exit;
            // Peter: I only check ASCII here because Pos can turn a Unicode character into '?'.
            if (Ord(Value[I]) < 128) and (Pos(Value[I], ':*?"<>|') <> 0) then exit;
            Part := Part + Value[I];
        end;
    end;
    Result := ExpandFileName(Value) = Value;
end;

function HasFiles(Dir: String): Boolean;
var
    Entry: TFindRec;
begin
    Result := FindFirst(AddBackslash(Dir) + '*', Entry);
    if not Result then exit;
    try
        repeat
            if (Entry.Name <> '.') and (Entry.Name <> '..') then exit;
        until not FindNext(Entry);
        Result := False;
    finally
        FindClose(Entry);
    end;
end;

function Marker: String;
begin
    if IsPortable then Result := 'claw.portable' else Result := 'claw.install';
end;

function CheckTarget(WriteTest: Boolean): String;
var
    Free, Total: Int64;
    Dir: String;
begin
    Result := 'Choose a full local path with room for Claw''s files. Avoid special characters, dot segments and long paths.';
    if not ValidPath(Target) then exit;

    if not IsPortable and (Registered <> '') and (CompareText(Target, Registered) <> 0) then
    begin
        Result := 'Update the registered copy at ' + Registered + '.';
        exit;
    end;

    Dir := AddBackslash(Target);
    if Pos(Uppercase(ExpandConstant('{win}\')), Uppercase(Dir)) = 1 then exit;
    if IsPortable and ((Pos(Uppercase(ExpandConstant('{commonpf64}\')), Uppercase(Dir)) = 1) or
        (Pos(Uppercase(ExpandConstant('{commonpf32}\')), Uppercase(Dir)) = 1)) then
    begin
        Result := 'Choose a writable folder for your portable copy.';
        exit;
    end;
    Result := 'Cannot check available disk space. Choose a local drive.';
    if not GetSpaceOnDisk64(Copy(Target, 1, 3), Free, Total) then exit;
    Result := 'There is not enough free space for this copy of Claw.';
    if Free < RequiredSpace then exit;

    if WriteTest then
    begin
        Result := 'This location is not writable or contains a redirected or unsafe folder. ';
        if IsPortable then Result := Result + 'Choose a writable local folder.'
        else Result := Result + 'Use Program Files or a protected local folder.';
        if not PrepareDirectory(Target, IsAdminInstallMode) then exit;
    end;

    Result := 'Choose an empty folder or the matching Claw copy. Installed and portable copies must stay separate.';
    if FileExists(Target) or (FileExists(Dir + 'claw.install') and IsPortable) or
       (FileExists(Dir + 'claw.portable') and not IsPortable) then exit;

    Upgrade := FileExists(Dir + Marker) and FileExists(Dir + 'Claw.exe') and
        (IsPortable or (Registered <> ''));
    if HasFiles(Target) and not Upgrade then exit;
    if IsPortable and (CompareText(Registered, Target) = 0) then exit;
    Result := '';
end;

function CheckPayload: String;
var
    Prior: TArrayOfString;
    Name, Path: String;
    I, J: Integer;
    Owned: Boolean;
begin
    Result := 'Close any program using ' + AddBackslash(Target) + Marker +
        ' and check that the installation manifest is accessible and not linked.';
    if not SafeEntry(Target, Marker, IsAdminInstallMode) then exit;
    if IsPortable and not Boolean(SafeEntry(Target, 'data\claw-first-run.txt', IsAdminInstallMode)) then
    begin
        Result := 'Check the portable data folder for redirected or read-only files.';
        exit;
    end;
    if Upgrade and not LoadStringsFromFile(AddBackslash(Target) + Marker, Prior) then exit;

    for I := 0 to GetArrayLength(Payload) - 1 do
    begin
        Name := Copy(Payload[I], 67, MaxInt);
        Path := AddBackslash(Target) + Name;
        Result := 'Close Claw and check for a linked, locked or unrelated file at ' + Path + '.';
        if not SafeEntry(Target, Name, IsAdminInstallMode) then exit;
        if FileExists(Path) then
        begin
            Owned := False;
            for J := 0 to GetArrayLength(Prior) - 1 do
            begin
                if Copy(Prior[J], 67, MaxInt) = Name then
                begin
                    Owned := CompareText(Copy(Prior[J], 1, 64), GetSHA256OfFile(Path)) = 0;
                    break;
                end;
            end;
            if not Owned then exit;
        end;
    end;
    Result := '';
end;

procedure VerifyCopy;
var
    Name, Path: String;
    I: Integer;
begin
    for I := 0 to GetArrayLength(Payload) - 1 do
    begin
        Name := Copy(Payload[I], 67, MaxInt);
        Path := AddBackslash(Target) + Name;
        if not FileExists(Path) or (CompareText(Copy(Payload[I], 1, 64), GetSHA256OfFile(Path)) <> 0) then
            RaiseException('Setup could not verify ' + Path + '.');
    end;
end;

procedure Place(Control: TControl; X, Y, W, H: Integer);
begin
    Control.SetBounds(ScaleX(X), ScaleY(Y), ScaleX(W), ScaleY(H));
end;

function LabelOn(Parent: TWinControl; X, Y, W, H: Integer; Text: String): TNewStaticText;
begin
    Result := TNewStaticText.Create(Parent);
    Result.Parent := Parent;
    Result.AutoSize := False;
    Result.WordWrap := True;
    Result.ShowAccelChar := False;
    Place(Result, X, Y, W, H);
    Result.Caption := Text;
end;

function CheckOn(Parent: TWinControl; Y: Integer; Text: String): TNewCheckBox;
begin
    Result := TNewCheckBox.Create(Parent);
    Result.Parent := Parent;
    Place(Result, 0, Y, 282, 17);
    Result.Caption := Text;
end;

procedure LayoutBook(Image: TBitmapImage; Title, Body: TNewStaticText);
begin
    Image.Stretch := True;
    Place(Image, 0, 0, 164, 314);
    Title.AutoSize := False;
    Title.Font.Name := 'Verdana';
    Title.Font.Size := 13;
    Title.Font.Style := [fsBold];
    Place(Title, 180, 16, 300, 48);
    Body.AutoSize := False;
    Body.WordWrap := True;
    Place(Body, 180, 75, 291, 212);
end;

procedure LayoutFrame;
begin
    with WizardForm do
    begin
        ClientWidth := ScaleX(497);
        ClientHeight := ScaleY(361);
        Place(OuterNotebook, 0, 0, 497, 314);
        Place(MainPanel, 0, 0, 497, 57);
        Place(Bevel1, 0, 57, 497, 2);
        WizardSmallBitmapImage.Stretch := True;
        Place(WizardSmallBitmapImage, 0, 0, 150, 57);
        PageNameLabel.AutoSize := False;
        PageNameLabel.Font.Size := 9;
        PageDescriptionLabel.AutoSize := False;
        Place(PageNameLabel, 158, 8, 334, 16);
        Place(PageDescriptionLabel, 164, 26, 329, 30);
        Place(InnerNotebook, 23, 74, 451, 231);
        Place(Bevel, 0, 314, 497, 2);
        BeveledLabel.Font.Color := clGrayText;
        BeveledLabel.AutoSize := False;
        Place(BeveledLabel, 6, 307, 97, 15);
        Place(BackButton, 249, 327, 74, 22);
        Place(NextButton, 325, 327, 74, 22);
        Place(CancelButton, 411, 327, 74, 22);
        LayoutBook(WizardBitmapImage, WelcomeLabel1, WelcomeLabel2);
        LayoutBook(WizardBitmapImage2, FinishedHeadingLabel, FinishedLabel);
        Place(FinishedLabel, 180, 75, 291, 70);
        Place(ProgressGauge, 0, 16, 451, 18);
    end;
end;

procedure LicenseKeys(Sender: TObject; var Key: Word; Shift: TShiftState);
begin
    if (WizardForm.CurPageID = LicensePage.ID) and ((Key = 33) or (Key = 34)) then
    begin
        SendMessage(Terms.Handle, $115, Key - 31, 0);
        Key := 0;
    end;
end;

procedure CreateLicense;
var
    Text: AnsiString;
begin
    ExtractTemporaryFile('LICENSE');
    if not LoadStringFromFile(ExpandConstant('{tmp}\LICENSE'), Text) or (Text = '') then
        RaiseException('Cannot read the Claw license.');

    LicensePage := CreateCustomPage(wpWelcome, 'License Agreement', 'Please review the license terms before installing ' + Product + '.');
    LabelOn(LicensePage.Surface, 0, 0, 451, 16, 'Press Page Down to see the rest of the agreement.');
    Terms := TNewMemo.Create(LicensePage);
    Terms.Parent := LicensePage.Surface;
    Place(Terms, 0, 23, 451, 151);
    Terms.ScrollBars := ssVertical;
    Terms.ReadOnly := True;
    Terms.WordWrap := True;
    Terms.Text := 'Claw is free and open-source software distributed under the MIT License.' + #13#10#13#10 +
        'You may use Claw for personal projects, professional work and commercial game development.' + #13#10#13#10 +
        'You retain the rights to your own original maps and creations. ' +
        'No royalties or attribution to Claw are required simply for creating content with the editor.' + #13#10#13#10 +
        'Third-party games, textures, models, sounds and other assets remain subject to their respective licenses.' + #13#10#13#10 +
        String(Text);
    LabelOn(LicensePage.Surface, 0, 184, 451, 42,
        'If you accept the terms of the agreement, click I Agree to continue. You must accept the agreement to install ' + Product + '.');
    WizardForm.KeyPreview := True;
    WizardForm.OnKeyDown := @LicenseKeys;
end;

function SpaceText(Bytes: Int64): String;
var
    Tenths, UnitSize: Int64;
    Suffix: String;
begin
    if Bytes >= 1073741824 then
    begin
        UnitSize := 1073741824;
        Suffix := ' GB';
    end
    else
    begin
        UnitSize := 1048576;
        Suffix := ' MB';
    end;
    Tenths := (Bytes div UnitSize) * 10 + ((Bytes mod UnitSize) * 10 + UnitSize div 2) div UnitSize;
    Result := IntToStr(Tenths div 10) + '.' + IntToStr(Tenths mod 10) + Suffix;
end;

procedure UpdateDestination(Sender: TObject);
var
    Free, Total: Int64;
    Problem: String;
begin
    Folders[SelectedMode] := Folder.Text;
    Target := FinalPath(Folder.Text);
    Problem := CheckTarget(False);
    if Problem = '' then
    begin
        FolderNote.Font.Color := clWindowText;
        GetSpaceOnDisk64(Copy(Target, 1, 3), Free, Total);
        FolderNote.Caption := 'Space required: ' + SpaceText(RequiredSpace) + #13#10 + 'Space available: ' + SpaceText(Free);
    end
    else
    begin
        FolderNote.Font.Color := $00000090;
        FolderNote.Caption := Problem;
    end;
    WizardForm.NextButton.Enabled := Problem = '';
end;

procedure SelectFolder(Sender: TObject);
begin
    if Portable.Checked and not MachineOnly then SelectedMode := 1 else SelectedMode := 0;
    Folder.Enabled := IsPortable or (Registered = '');
    BrowseButton.Enabled := Folder.Enabled;
    Folder.Text := Folders[SelectedMode];
    UpdateDestination(nil);
end;

procedure Browse(Sender: TObject);
var
    Path: String;
begin
    Path := Folder.Text;
    if BrowseForFolder('Choose the destination folder for Claw', Path, True) then Folder.Text := FinalPath(Path);
end;

procedure CreateLocation;
var
    Box: TBevel;
    Title: TNewStaticText;
begin
    Folders[0] := ExpandConstant('{commonpf64}\claw');
    if Registered <> '' then Folders[0] := Registered;
    if not MachineOnly then Folders[1] := ExpandConstant('{userdesktop}\claw');
    Menu[0] := not MachineOnly;

    FolderPage := CreateCustomPage(LicensePage.ID, 'Choose Install Location', 'Choose the folder in which to install ' + Product + '.');
    LabelOn(FolderPage.Surface, 0, 0, 451, 42, 'Setup will install ' + Product +
        ' in the following folder. To install in a different folder, click Browse and select another folder. Click Next to continue.');
    Portable := CheckOn(FolderPage.Surface, 44, 'Create a &portable copy');
    Portable.OnClick := @SelectFolder;
    Portable.Enabled := not MachineOnly;
    if MachineOnly then
        LabelOn(FolderPage.Surface, 16, 62, 426, 40, 'Setup already has administrator rights. You can install for all users here. For a portable copy, extract the Windows ZIP.')
    else
        LabelOn(FolderPage.Surface, 16, 62, 426, 40, 'Keep settings and recovery drafts in the Claw folder.').Font.Color := $404040;

    Box := TBevel.Create(FolderPage);
    Box.Parent := FolderPage.Surface;
    Box.Shape := bsFrame;
    Place(Box, 0, 120, 450, 49);
    Title := LabelOn(FolderPage.Surface, 8, 113, 104, 15, ' Destination Folder ');
    Folder := TNewEdit.Create(FolderPage);
    Folder.Parent := FolderPage.Surface;
    Place(Folder, 16, 134, 316, 22);
    Folder.OnChange := @UpdateDestination;
    Title.FocusControl := Folder;
    BrowseButton := TNewButton.Create(FolderPage);
    BrowseButton.Parent := FolderPage.Surface;
    Place(BrowseButton, 344, 134, 88, 22);
    BrowseButton.Caption := '&Browse...';
    BrowseButton.OnClick := @Browse;
    FolderNote := LabelOn(FolderPage.Surface, 0, 189, 451, 42, '');
end;

function ThemeKey: String;
begin
    case Theme.ItemIndex of
        0: Result := 'light';
        1: Result := 'dark';
        2: Result := 'steam-olive';
    else
        Result := 'keep';
    end;
end;

procedure CreateOptions;
var
    Title: TNewStaticText;
begin
    OptionsPage := CreateCustomPage(FolderPage.ID, 'Installation Options', 'Choose the options you want for ' + Product + '.');
    DesktopLink := CheckOn(OptionsPage.Surface, 14, 'Create a &desktop shortcut');
    MenuLink := CheckOn(OptionsPage.Surface, 43, 'Create a &Start menu entry');
    Title := LabelOn(OptionsPage.Surface, 0, 84, 76, 19, 'Editor theme:');
    Theme := TNewComboBox.Create(OptionsPage);
    Theme.Parent := OptionsPage.Surface;
    Place(Theme, 77, 80, 158, 22);
    Theme.Style := csDropDownList;
    Theme.Items.Add('Light');
    Theme.Items.Add('Dark');
    Theme.Items.Add('Steam Olive');
    Title.FocusControl := Theme;
    Details := CheckOn(OptionsPage.Surface, 124, 'Show installation d&etails');
    if MachineOnly then
    begin
        DesktopLink.Visible := False;
        MenuLink.Visible := False;
        Title.Visible := False;
        Theme.Visible := False;
        LabelOn(OptionsPage.Surface, 0, 14, 451, 92, 'Setup will install Claw for all users. Start Claw from the installation folder with your usual Windows account. You can configure your game and theme in Tools > Options.');
    end;
    Destination := LabelOn(OptionsPage.Surface, 0, 211, 451, 18, '');
    Destination.WordWrap := False;
    Destination.ShowHint := True;
end;

procedure SelectDefaults;
begin
    if MachineOnly then
    begin
        Destination.Caption := 'Install to: ' + Target;
        Destination.Hint := Destination.Caption;
        exit;
    end;

    if IsPortable then
    begin
        RequestPath := AddBackslash(Target) + 'data\claw-first-run.txt';
        Destination.Caption := 'Portable copy: ' + Target;
    end
    else
    begin
        RequestPath := ExpandConstant('{localappdata}\Claw\Claw\claw-first-run.txt');
        Destination.Caption := 'Install to: ' + Target;
    end;
    Destination.Hint := Destination.Caption;
    Existing := Upgrade or FileExists(RequestPath) or
        (IsPortable and (FileExists(AddBackslash(Target) + 'data\Editor.json') or
                         FileExists(AddBackslash(Target) + 'data\Editor.json.bak') or
                         FileExists(AddBackslash(Target) + 'data\GameProfiles.json') or
                         FileExists(AddBackslash(Target) + 'data\Editor.ini'))) or (not IsPortable and
        (FileExists(ExpandConstant('{userappdata}\Claw\Editor.json')) or
         FileExists(ExpandConstant('{userappdata}\Claw\Editor.json.bak')) or
         FileExists(ExpandConstant('{userappdata}\Claw\GameProfiles.json')) or
         RegKeyExists(HKCU, 'Software\Claw\Editor') or RegKeyExists(HKCU, 'Software\PBLE\Editor') or
         RegKeyExists(HKCU, 'Software\Project-W\Editor')));
    if PreviousTarget <> RequestPath then
    begin
        PreviousTarget := RequestPath;
        if Theme.Items.Count > 3 then Theme.Items.Delete(3);
        if Existing then Theme.ItemIndex := Theme.Items.Add('Keep existing theme')
        else Theme.ItemIndex := 0;
    end;
    DesktopLink.Checked := Desktop[SelectedMode];
    MenuLink.Checked := Menu[SelectedMode];
end;

procedure AddDetail(Text: String);
begin
    StatusText.Caption := Text;
    FileLog.Lines.Add(Text);
    if FileLog.Visible then SendMessage(FileLog.Handle, $115, 7, 0);
end;

procedure ExpandLog(Sender: TObject);
begin
    ShowButton.Visible := False;
    FileLog.Visible := True;
    SendMessage(FileLog.Handle, $115, 7, 0);
end;

procedure Progress(Index, Percent: Integer);
begin
    if (Index >= 0) and (Index < GetArrayLength(Payload)) then
        AddDetail('Extract: ' + Copy(Payload[Index], 67, MaxInt));
    if (Percent >= 0) and (Percent <= 1000) then
        WizardForm.ProgressGauge.Position := Percent;
end;

procedure FileStarting;
var
    I: Integer;
    Name: String;
begin
    Name := CurrentFilename;
    if Pos('{app}\', Name) = 1 then Delete(Name, 1, 6)
    else if CompareText(Copy(Name, 1, Length(Target) + 1), AddBackslash(Target)) = 0 then
        Delete(Name, 1, Length(Target) + 1);
    if not IsAdminInstallMode then
        AddDetail('Extract: ' + Name)
    else
        for I := 0 to GetArrayLength(Payload) - 1 do
            if CompareText(Copy(Payload[I], 67, MaxInt), Name) = 0 then
            begin
                NotifyProgress(Receiver, I, -1);
                exit;
            end;
end;

procedure CurInstallProgressChanged(CurProgress, MaxProgress: Integer);
var
    Position: Int64;
begin
    if IsAdminInstallMode then
    begin
        Position := CurProgress;
        if MaxProgress > 0 then NotifyProgress(Receiver, -1, (Position * 1000) div MaxProgress);
    end
    else
    begin
        WizardForm.NextButton.Visible := True;
        WizardForm.NextButton.Enabled := False;
        WizardForm.CancelButton.Visible := True;
        WizardForm.CancelButton.Enabled := False;
    end;
end;

procedure ShowProgress;
begin
    with WizardForm do
    begin
        InnerNotebook.ActivePage := InstallingPage;
        StatusLabel.Visible := False;
        FilenameLabel.Visible := False;
        if IsPortable then
        begin
            PageNameLabel.Caption := 'Extracting';
            PageDescriptionLabel.Caption := 'Please wait while ' + Product + ' is being extracted.';
        end
        else
        begin
            PageNameLabel.Caption := 'Installing';
            PageDescriptionLabel.Caption := 'Please wait while ' + Product + ' is being installed.';
        end;
        BackButton.Visible := True;
        BackButton.Enabled := False;
        NextButton.Visible := True;
        NextButton.Caption := '&Next >';
        NextButton.Enabled := False;
        CancelButton.Visible := True;
        CancelButton.Enabled := False;
    end;
    if IsPortable or MachineBusy then
    begin
        FileLog.Clear;
        FileLog.Visible := Details.Checked;
        ShowButton.Visible := not Details.Checked;
        AddDetail('Output folder: ' + Target);
    end;
end;

procedure UpdateTiming(Sender: TObject);
begin
    if MachineOnly then RunNote.Caption := 'Start Claw.exe from the installation folder with your usual Windows account.'
    else if not UserReady then RunNote.Caption := 'Personal setup was incomplete. Finish will leave Claw closed.'
    else if Existing then RunNote.Caption := 'Your existing game configuration will be kept.'
    else if RunEditor.Checked then RunNote.Caption := 'Game Profiles will open when you click Finish.'
    else RunNote.Caption := 'Game Profiles will open the first time you start Claw.';
end;

procedure InitializeWizard;
begin
    ExtractTemporaryFile('files.txt');
    if not LoadStringsFromFile(ExpandConstant('{tmp}\files.txt'), Payload) or (GetArrayLength(Payload) = 0) then
        RaiseException('Cannot read the setup file list.');
    if IsAdminInstallMode then
    begin
        Receiver := StrToIntDef(ExpandConstant('{param:Progress}'), 0);
        exit;
    end;

    LayoutFrame;
    CreateLicense;
    CreateLocation;
    CreateOptions;
    StatusText := LabelOn(WizardForm.InstallingPage, 0, 0, 451, 16, '');
    ShowButton := TNewButton.Create(WizardForm);
    ShowButton.Parent := WizardForm.InstallingPage;
    Place(ShowButton, 3, 42, 94, 22);
    ShowButton.Caption := 'Show &details';
    ShowButton.OnClick := @ExpandLog;
    FileLog := TNewMemo.Create(WizardForm);
    FileLog.Parent := WizardForm.InstallingPage;
    Place(FileLog, 0, 42, 451, 179);
    FileLog.ReadOnly := True;
    FileLog.ScrollBars := ssVertical;
    FileLog.Visible := False;

    RunEditor := CheckOn(WizardForm.FinishedPage, 146, '&Run ' + Product);
    RunEditor.Left := ScaleX(180);
    RunEditor.Color := clWhite;
    RunEditor.Checked := True;
    RunEditor.OnClick := @UpdateTiming;
    RunNote := LabelOn(WizardForm.FinishedPage, 196, 165, 279, 65, '');
    RunNote.Font.Color := $404040;
end;

function LinkName(Desktop: Boolean): String;
begin
    if Desktop then Result := ExpandConstant('{userdesktop}\Claw')
    else Result := ExpandConstant('{userprograms}\Claw');
    if IsPortable then Result := Result + ' (Portable)';
    Result := Result + '.lnk';
end;

function OwnedLink(Path, Dir: String): Boolean;
var
    Shell, Link: Variant;
begin
    Result := False;
    try
        Shell := CreateOleObject('WScript.Shell');
        Link := Shell.CreateShortcut(Path);
        Result := (CompareText(Link.TargetPath, AddBackslash(Dir) + 'Claw.exe') = 0) and
            (Link.Description = 'Claw - Peter Brev') and (Link.Arguments = '');
    except
        Log(GetExceptionMessage);
    end;
end;

function SaveLink(Desktop: Boolean): Boolean;
var
    Path, Temp: String;
begin
    Path := LinkName(Desktop);
    if FileExists(Path) then
    begin
        Result := OwnedLink(Path, Target);
        exit;
    end;
    Temp := Path + '.' + GetDateTimeString('yyyymmddhhnnsszzz', '-', ':') + '.lnk';
    Result := False;
    if FileExists(Temp) or not ForceDirectories(ExtractFileDir(Path)) then exit;
    CreateShellLink(Temp, 'Claw - Peter Brev', AddBackslash(Target) + 'Claw.exe', '', Target, '', 0, SW_SHOWNORMAL);
    Result := RenameFile(Temp, Path);
    if not Result then DeleteFile(Temp);
end;

function UserSteps: String;
var
    ID, Temp, Profiles: String;
begin
    Result := '';
    if not ChoicesSaved and ((ThemeKey <> 'keep') or not Existing) then
    begin
        Result := 'Could not save your first-run choices in ' + RequestPath;
        if not ForceDirectories(ExtractFileDir(RequestPath)) then exit;
        ID := GetDateTimeString('yyyymmddhhnnsszzz', '-', ':');
        Temp := RequestPath + '.' + ID + '.tmp';
        if Existing then Profiles := 'keep' else Profiles := 'pending';
        if FileExists(Temp) or not SaveStringToFile(Temp, ID + #13#10 + ThemeKey + #13#10 + Profiles + #13#10, False) then exit;
        if not MoveFileEx(Temp, RequestPath, 9) then
        begin
            DeleteFile(Temp);
            exit;
        end;
    end;
    if not ChoicesSaved and (ThemeKey <> 'keep') then AddDetail('Set editor theme: ' + Theme.Text);
    ChoicesSaved := True;
    Result := 'Could not create ' + LinkName(True) + '. Check for an unrelated shortcut.';
    if DesktopLink.Checked then
    begin
        if not SaveLink(True) then exit;
        AddDetail('Create shortcut: Desktop');
    end;
    Result := 'Could not create ' + LinkName(False) + '. Check for an unrelated shortcut.';
    if MenuLink.Checked then
    begin
        if not SaveLink(False) then exit;
        AddDetail('Create shortcut: Start menu');
    end;
    AddDetail('Completed');
    Result := '';
end;

procedure CurStepChanged(Step: TSetupStep);
var
    Problem: String;
begin
    if (Step <> ssPostInstall) or IsAdminInstallMode or MachineOnly then exit;
    repeat
        try
            Problem := UserSteps;
        except
            Problem := GetExceptionMessage;
        end;
        UserReady := Problem = '';
        if UserReady then exit;
    until MsgBox('Claw is installed at ' + Target + '.' + #13#10#13#10 + Problem + #13#10#13#10 + 'Retry your personal setup, or cancel to leave Claw closed.', mbError, MB_RETRYCANCEL) <> IDRETRY;
end;

function InstallMachine: String;
var
    Code, Status: Integer;
begin
    Result := '';
    MachineBusy := True;
    ShowProgress;
    WizardForm.ProgressGauge.Max := 1000;
    WizardForm.ProgressGauge.Position := 0;
    try
        Code := InstallForAllUsers(WizardForm.Handle, ExpandConstant('{srcexe}'), Target, Status, CreateCallback(@Progress));
    finally
        MachineBusy := False;
    end;
    if Code = 1223 then Result := 'Administrator approval was cancelled.'
    else if Code <> 0 then Result := SysErrorMessage(Code)
    else if Status = 1 then Result := 'Windows could not start the administrative stage. Retry or go back to choose a portable copy.'
    else if Status <> 0 then Result := 'Installation stopped (exit code ' + IntToStr(Status) +
        '). Close Claw or go back and choose a protected folder such as Program Files.'
    else if not FileExists(AddBackslash(Target) + 'Claw.exe') or
        not FileExists(AddBackslash(Target) + Marker) then Result := 'Could not verify the installed copy.';

    if Result <> '' then
        with WizardForm do
        begin
            InnerNotebook.ActivePage := OptionsPage.Surface;
            PageNameLabel.Caption := OptionsPage.Caption;
            PageDescriptionLabel.Caption := OptionsPage.Description;
            BackButton.Enabled := True;
            NextButton.Enabled := True;
            NextButton.Caption := '&Install';
            CancelButton.Enabled := True;
        end;
end;

function NextButtonClick(Page: Integer): Boolean;
var
    Problem: String;
begin
    Result := not MachineBusy;
    if MachineBusy or IsAdminInstallMode then exit;
    if Page = FolderPage.ID then
    begin
        Target := FinalPath(Folder.Text);
        Problem := CheckTarget(False);
        if Problem = '' then
        begin
            Folder.Text := Target;
            SelectDefaults;
            if IsPortable then WizardForm.DirEdit.Text := Target
            else WizardForm.DirEdit.Text := ExpandConstant('{tmp}');
        end;
    end
    else if Page = OptionsPage.ID then
    begin
        Problem := CheckTarget(IsPortable);
        if (Problem = '') and not IsPortable then Problem := InstallMachine;
    end;
    Result := Problem = '';
    if not Result then MsgBox(Problem, mbError, MB_OK);
end;

function BackButtonClick(Page: Integer): Boolean;
begin
    Result := not MachineBusy;
    if Result and (Page = OptionsPage.ID) then
    begin
        Desktop[SelectedMode] := DesktopLink.Checked;
        Menu[SelectedMode] := MenuLink.Checked;
    end;
end;

procedure CancelButtonClick(Page: Integer; var Cancel, Confirm: Boolean);
begin
    if MachineBusy then
    begin
        Cancel := False;
        Confirm := False;
    end;
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
begin
    Result := '';
    if not CopyHere then exit;
    if IsAdminInstallMode then Target := WizardDirValue;
    if CompareText(Target, WizardDirValue) <> 0 then
    begin
        Result := 'The selected destination changed. Go back and select it again.';
        exit;
    end;
    Result := CheckTarget(IsAdminInstallMode);
    if Result = '' then Result := CheckPayload;
end;

procedure CurPageChanged(Page: Integer);
begin
    if IsAdminInstallMode then exit;
    WizardForm.BeveledLabel.Visible := (Page <> wpWelcome) and (Page <> wpFinished);
    WizardForm.BackButton.Caption := '< &Back';
    WizardForm.NextButton.Caption := '&Next >';
    if Page = LicensePage.ID then
    begin
        WizardForm.NextButton.Enabled := True;
        WizardForm.NextButton.Caption := 'I &Agree';
        WizardForm.ActiveControl := WizardForm.NextButton;
    end
    else if Page = FolderPage.ID then
    begin
        SelectFolder(nil);
        if Folder.Enabled then
        begin
            WizardForm.ActiveControl := Folder;
            Folder.SelStart := 0;
            Folder.SelLength := Length(Folder.Text);
        end;
    end
    else if Page = OptionsPage.ID then
    begin
        if IsPortable then WizardForm.NextButton.Caption := '&Extract'
        else WizardForm.NextButton.Caption := '&Install';
    end
    else if Page = wpInstalling then ShowProgress
    else if Page = wpFinished then
        with WizardForm do
        begin
            NextButton.Caption := '&Finish';
            FinishedHeadingLabel.Caption := 'Completing ' + Product + #13#10 + 'Setup';
            if IsPortable then FinishedLabel.Caption := 'Your portable copy of ' + Product + ' is ready.'
            else FinishedLabel.Caption := Product + ' has been installed on your computer.';
            FinishedLabel.Caption := FinishedLabel.Caption + #13#10#13#10 + 'Click Finish to close Setup.';
            BackButton.Visible := True;
            BackButton.Enabled := False;
            CancelButton.Visible := True;
            CancelButton.Enabled := False;
            RunEditor.Checked := UserReady;
            RunEditor.Enabled := UserReady;
            UpdateTiming(nil);
        end;
end;

procedure DeinitializeSetup;
var
    Error: Integer;
begin
    if not IsAdminInstallMode and not MachineOnly and UserReady and RunEditor.Checked then
        if not Exec(AddBackslash(Target) + 'Claw.exe', '', Target, SW_SHOWNORMAL, ewNoWait, Error) then
            MsgBox('Claw could not start. ' + SysErrorMessage(Error) + #13#10 +
                'Your setup choices will be available when you start Claw directly.', mbError, MB_OK);
end;

procedure CurUninstallStepChanged(Step: TUninstallStep);
var
    I: Integer;
    Path: String;
begin
    if Step <> usUninstall then exit;
    for I := 0 to 1 do
    begin
        Path := LinkName(I = 0);
        if FileExists(Path) and OwnedLink(Path, ExpandConstant('{app}')) then DeleteFile(Path);
    end;
end;
