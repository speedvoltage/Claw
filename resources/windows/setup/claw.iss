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
WizardStyle=classic
WizardImageStretch=yes
WizardResizable=no
AllowCancelDuringInstall=yes
CloseApplications=no
RestartApplications=no
Uninstallable=IsAdminInstallMode
CreateUninstallRegKey=IsAdminInstallMode
UninstallDisplayIcon={app}\Claw.exe
OutputBaseFilename=Claw-Setup-{#Version}-{#BuildNumber}-{#Revision}-x64
Compression=lzma2/fast
SolidCompression=yes

[Messages]
SetupWindowTitle=Setup - Claw
WelcomeLabel2=This wizard will guide you through setting up Claw {#Version} (Build {#BuildNumber}, Revision {#Revision}), a level editor for GoldSrc and Xash3D.%n%nYou can install Claw on this computer or create a portable copy to take with you.%n%nClose any running copies of Claw before continuing.
ClickNext=Click Next to continue.
ReadyLabel1=Review your choices before continuing.
ReadyLabel2a=Click Back to change your choices.

[Files]
Source: "{#Stage}\setup_support.dll"; Flags: dontcopy
Source: "{#Stage}\files.txt"; Flags: dontcopy
Source: "{#Stage}\release\LICENSE"; Flags: dontcopy
Source: "{#Stage}\release\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs; Check: CopyHere
Source: "{#Stage}\files.txt"; DestDir: "{app}"; DestName: "claw.portable"; Flags: ignoreversion; Check: IsPortable; AfterInstall: VerifyCopy
Source: "{#Stage}\files.txt"; DestDir: "{app}"; DestName: "claw.install"; Flags: ignoreversion; Check: IsAdminInstallMode; AfterInstall: VerifyCopy

[Code]
const
    UninstallKey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\Claw.Editor.x64_is1';
    RequiredSpace = {#RequiredBytes};
    MaxRelative = {#MaxRelative};

var
    LicensePage: Integer;
    ModePage, FolderPage, LinkPage, GamePage, ThemePage: TWizardPage;
    Machine, Portable, ConfigureNow, ConfigureLater, KeepProfiles: TNewRadioButton;
    Light, Dark, Olive, KeepTheme: TNewRadioButton;
    DesktopLink, MenuLink: TNewCheckBox;
    Folder, Destination: TNewEdit;
    BrowseButton: TNewButton;
    LinkNote, FolderNote: TNewStaticText;
    Folders: array[0..1] of String;
    Desktop, Menu: array[0..1] of Boolean;
    Registered, Target, PreviousTarget, RequestPath: String;
    UserReady, Upgrade, ChoicesSaved: Boolean;
    SelectedMode: Integer;

function InstallForAllUsers(Window: HWND; Setup, Dir: String; var Status: Integer): Integer;
    external 'InstallForAllUsers@files:setup_support.dll stdcall setuponly';
function PrepareDirectory(Dir: String; Admin: LongBool): LongBool;
    external 'PrepareDirectory@files:setup_support.dll stdcall setuponly';
function SafeEntry(Dir, Relative: String; Admin: LongBool): LongBool;
    external 'SafeEntry@files:setup_support.dll stdcall setuponly';
function MoveFileEx(Existing, NewName: String; Flags: Cardinal): Boolean;
    external 'MoveFileExW@kernel32.dll stdcall';

function IsPortable: Boolean;
begin
    Result := not IsAdminInstallMode and (SelectedMode = 1);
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
        Result := not IsAdmin and not WizardSilent and (Stage = '');

    if not Result then
    begin
        SuppressibleMsgBox('Start Claw Setup normally, without Run as administrator. ' +
            'Windows will ask for approval only when installing for all users.', mbError, MB_OK, IDOK);
        exit;
    end;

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
    Part: String;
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
            Part := '';
        end
        else
        begin
            if (Ord(Value[I]) < 32) or (Pos(Value[I], ':*?"<>|') <> 0) then exit;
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
    Files, Prior: TArrayOfString;
    Name, Path: String;
    I, J: Integer;
    Owned: Boolean;
begin
    Result := 'Unable to verify the Claw file list.';
    if not LoadStringsFromFile(ExpandConstant('{tmp}\files.txt'), Files) then exit;
    if not SafeEntry(Target, Marker, IsAdminInstallMode) then exit;
    if IsPortable and not Boolean(SafeEntry(Target, 'data\claw-first-run.txt', IsAdminInstallMode)) then
    begin
        Result := 'Check the portable data folder for redirected or read-only files.';
        exit;
    end;
    if Upgrade and not LoadStringsFromFile(AddBackslash(Target) + Marker, Prior) then exit;

    for I := 0 to GetArrayLength(Files) - 1 do
    begin
        Name := Copy(Files[I], 67, MaxInt);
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
    Files: TArrayOfString;
    Name, Path: String;
    I: Integer;
begin
    if not LoadStringsFromFile(ExpandConstant('{tmp}\files.txt'), Files) then
        RaiseException('Cannot read the setup file list.');

    for I := 0 to GetArrayLength(Files) - 1 do
    begin
        Name := Copy(Files[I], 67, MaxInt);
        Path := AddBackslash(Target) + Name;
        if not FileExists(Path) or (CompareText(Copy(Files[I], 1, 64), GetSHA256OfFile(Path)) <> 0) then
            RaiseException('Setup could not verify ' + Path + '.');
    end;
end;

function LabelOn(Page: TWizardPage; Y, Indent: Integer; Text: String): TNewStaticText;
begin
    Result := TNewStaticText.Create(Page);
    Result.Parent := Page.Surface;
    Result.AutoSize := False;
    Result.WordWrap := True;
    Result.SetBounds(ScaleX(Indent), ScaleY(Y), Page.SurfaceWidth - ScaleX(Indent), ScaleY(54));
    Result.Caption := Text;
    if Text <> '' then Result.AdjustHeight;
end;

function OptionOn(Page: TWizardPage; Y: Integer; Text, Description: String): TNewRadioButton;
begin
    Result := TNewRadioButton.Create(Page);
    Result.Parent := Page.Surface;
    Result.SetBounds(0, ScaleY(Y), Page.SurfaceWidth, ScaleY(22));
    Result.Caption := Text;
    if Description <> '' then
    begin
        Result.Font.Style := [fsBold];
        LabelOn(Page, Y + 24, 21, Description);
    end;
end;

function CheckOn(Y: Integer; Text: String): TNewCheckBox;
begin
    Result := TNewCheckBox.Create(LinkPage);
    Result.Parent := LinkPage.Surface;
    Result.SetBounds(0, ScaleY(Y), LinkPage.SurfaceWidth, ScaleY(24));
    Result.Caption := Text;
end;

procedure UpdateDestination(Sender: TObject);
begin
    Folders[SelectedMode] := Folder.Text;
    Destination.Text := FinalPath(Folder.Text);
    Destination.SelStart := Length(Destination.Text);
end;

procedure Browse(Sender: TObject);
var
    Path: String;
begin
    Path := Folder.Text;
    if BrowseForFolder('Choose the parent folder for Claw', Path, True) then Folder.Text := Path;
end;

function ThemeKey: String;
begin
    if KeepTheme.Checked then Result := 'keep'
    else if Dark.Checked then Result := 'dark'
    else if Olive.Checked then Result := 'steam-olive'
    else Result := 'light';
end;

function LicenseInformation: Integer;
var
    Terms: AnsiString;
    Introduction: String;
    Page: TOutputMsgMemoWizardPage;
begin
    ExtractTemporaryFile('LICENSE');
    if not LoadStringFromFile(ExpandConstant('{tmp}\LICENSE'), Terms) or (Terms = '') then
        RaiseException('Cannot read the Claw license.');

    Introduction := 'Claw is free and open-source software distributed under the MIT License.' + #13#10#13#10 +
        'You may use Claw for personal projects, professional work and commercial game development.' + #13#10#13#10 +
        'You retain the rights to your own original maps and creations. ' +
        'No royalties or attribution to Claw are required simply for creating content with the editor.' + #13#10#13#10 +
        'Third-party games, textures, models, sounds and other assets remain subject to their respective licenses.';
    Page := CreateOutputMsgMemoPage(wpWelcome, 'License Information', 'Review the license for Claw.', '',
        AnsiString(Introduction + #13#10#13#10) + Terms);
    Result := Page.ID;
end;

procedure InitializeWizard;
var
    Title: TNewStaticText;
begin
    ExtractTemporaryFile('files.txt');
    if IsAdminInstallMode then exit;

    WizardForm.WelcomeLabel1.Caption := 'Welcome to the Claw' + #13#10 + 'Setup Wizard';
    WizardForm.WelcomeLabel1.Font.Size := 16;
    WizardForm.WelcomeLabel1.AdjustHeight;
    WizardForm.WelcomeLabel2.Top := WizardForm.WelcomeLabel1.Top + WizardForm.WelcomeLabel1.Height + ScaleY(24);
    WizardForm.WelcomeLabel2.AdjustHeight;
    Folders[0] := ExpandConstant('{commonpf64}');
    if Registered <> '' then Folders[0] := Registered;
    Folders[1] := ExpandConstant('{userdesktop}');
    Menu[0] := True;

    LicensePage := LicenseInformation;
    ModePage := CreateCustomPage(LicensePage, 'Setup Type', 'How would you like to use Claw?');
    Machine := OptionOn(ModePage, 8, '&Install Claw',
        'Install Claw for all users on this computer. Each user keeps their own settings. Windows will ask for administrator approval.');
    Portable := OptionOn(ModePage, 94, 'Create a &portable copy',
        'Keep the editor, preferences and recovery files together in one folder. You can move it to another drive.');
    Machine.Checked := True;
    LabelOn(ModePage, 192, 0, 'Portable setup does not register Claw in Windows or require administrator access.');

    FolderPage := CreateCustomPage(ModePage.ID, 'Select Destination Location', 'Where should Setup install Claw?');
    LabelOn(FolderPage, 5, 0, 'Choose a parent folder. Setup will add claw unless the path already ends with that folder name.');
    Title := LabelOn(FolderPage, 62, 0, '&Parent folder');
    Folder := TNewEdit.Create(FolderPage);
    Folder.Parent := FolderPage.Surface;
    Folder.SetBounds(0, ScaleY(84), FolderPage.SurfaceWidth - ScaleX(96), ScaleY(24));
    Folder.OnChange := @UpdateDestination;
    Title.FocusControl := Folder;
    BrowseButton := TNewButton.Create(FolderPage);
    BrowseButton.Parent := FolderPage.Surface;
    BrowseButton.SetBounds(FolderPage.SurfaceWidth - ScaleX(88), Folder.Top - ScaleY(1), ScaleX(88), ScaleY(26));
    BrowseButton.Caption := '&Browse...';
    BrowseButton.OnClick := @Browse;
    LabelOn(FolderPage, 124, 0, 'Destination');
    Destination := TNewEdit.Create(FolderPage);
    Destination.Parent := FolderPage.Surface;
    Destination.SetBounds(0, ScaleY(146), FolderPage.SurfaceWidth, ScaleY(24));
    Destination.ReadOnly := True;
    FolderNote := LabelOn(FolderPage, 194, 0, '');

    LinkPage := CreateCustomPage(FolderPage.ID, 'Select Shortcuts', 'Where should Setup create shortcuts for Claw?');
    LabelOn(LinkPage, 6, 0, 'Select any shortcuts you would like to create, then click Next.');
    DesktopLink := CheckOn(58, 'Create a &desktop shortcut');
    MenuLink := CheckOn(94, 'Create a &Start menu entry');
    LinkNote := LabelOn(LinkPage, 165, 0, '');

    GamePage := CreateCustomPage(LinkPage.ID, 'Game Configuration', 'When would you like to configure your game?');
    ConfigureNow := OptionOn(GamePage, 0, 'When I click &Finish', 'Launch Claw and open Game Profiles as soon as setup is complete.');
    ConfigureLater := OptionOn(GamePage, 73, 'When I first &start Claw', 'Leave Claw closed. Open Game Profiles when I start the editor myself.');
    KeepProfiles := OptionOn(GamePage, 150, '&Keep existing configuration', '');
    LabelOn(GamePage, 190, 0, 'Game Profiles lets you set up GoldSrc or Xash3D, textures and build tools. You can skip this step and return to it later.');

    ThemePage := CreateCustomPage(GamePage.ID, 'Editor Appearance', 'Which theme would you like to use in Claw?');
    Light := OptionOn(ThemePage, 50, '&Light', '');
    Dark := OptionOn(ThemePage, 84, '&Dark', '');
    Olive := OptionOn(ThemePage, 118, '&Steam Olive', '');
    KeepTheme := OptionOn(ThemePage, 244, '&Keep existing theme', '');
end;

procedure SelectFolder;
begin
    if Portable.Checked then SelectedMode := 1 else SelectedMode := 0;
    Folder.Text := Folders[SelectedMode];
    Folder.Enabled := IsPortable or (Registered = '');
    BrowseButton.Enabled := Folder.Enabled;
    if IsPortable then
    begin
        FolderPage.Description := 'Where should Setup extract Claw?';
        FolderNote.Caption := 'Choose a folder where you can save settings and recovery files.';
        LinkNote.Caption := 'Portable links are named Claw (Portable). Moving the folder can break these shortcuts.';
    end
    else
    begin
        FolderPage.Description := 'Where should Setup install Claw?';
        FolderNote.Caption := 'Your preferences and recovery files will stay in your Windows user profile.';
        if Registered <> '' then FolderNote.Caption := 'Setup will update the registered installation at this location.';
        LinkNote.Caption := 'These shortcuts will be created for your Windows account. You can also launch Claw.exe directly.';
    end;
    DesktopLink.Checked := Desktop[SelectedMode];
    MenuLink.Checked := Menu[SelectedMode];
    UpdateDestination(nil);
end;

procedure SelectDefaults;
var
    Existing: Boolean;
begin
    if IsPortable then RequestPath := AddBackslash(Target) + 'data\claw-first-run.txt'
    else RequestPath := ExpandConstant('{localappdata}\Claw\Claw\claw-first-run.txt');

    Existing := Upgrade or FileExists(RequestPath) or (not IsPortable and
        (RegKeyExists(HKCU, 'Software\Claw\Editor') or RegKeyExists(HKCU, 'Software\PBLE\Editor') or
         RegKeyExists(HKCU, 'Software\Project-W\Editor')));
    KeepProfiles.Visible := Existing;
    KeepTheme.Visible := Existing;
    if PreviousTarget <> RequestPath then
    begin
        PreviousTarget := RequestPath;
        if Existing then
        begin
            KeepProfiles.Checked := True;
            KeepTheme.Checked := True;
        end
        else
        begin
            ConfigureNow.Checked := True;
            Light.Checked := True;
        end;
    end;
end;

function UpdateReadyMemo(Space, NewLine, User, Dir, Kind, Components, Group, Tasks: String): String;
var
    Mode, Links, Timing, Theme, Note: String;
begin
    Result := '';
    if IsAdminInstallMode then exit;
    if IsPortable then
    begin
        Mode := 'Portable copy';
        Note := 'To remove this copy, back up your data before deleting the folder.';
    end
    else
    begin
        Mode := 'Install for all users';
        Note := 'Windows will request administrator approval to install Claw.';
    end;
    Links := '';
    if DesktopLink.Checked then Links := 'Desktop';
    if MenuLink.Checked then
    begin
        if Links <> '' then Links := Links + ', ';
        Links := Links + 'Start menu';
    end;
    if Links = '' then Links := 'None';
    if ConfigureNow.Checked then Timing := 'Open Game Profiles on Finish'
    else if ConfigureLater.Checked then Timing := 'Open Game Profiles on first launch'
    else Timing := 'Keep existing configuration';
    if KeepTheme.Checked then Theme := 'Keep existing theme'
    else if Dark.Checked then Theme := 'Dark'
    else if Olive.Checked then Theme := 'Steam Olive'
    else Theme := 'Light';

    Result := 'Setup type:  ' + Mode + NewLine + 'Destination:  ' + Target + NewLine +
        'Shortcuts:  ' + Links + NewLine + 'Game configuration:  ' + Timing + NewLine +
        'Editor theme:  ' + Theme + NewLine + 'Required space:  ' +
        IntToStr((RequiredSpace + 1048575) div 1048576) + ' MB' + NewLine + NewLine + Note;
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
    if not ChoicesSaved and (not KeepTheme.Checked or not KeepProfiles.Checked) then
    begin
        Result := 'Could not save your first-run choices in ' + RequestPath;
        if not ForceDirectories(ExtractFileDir(RequestPath)) then exit;
        ID := GetDateTimeString('yyyymmddhhnnsszzz', '-', ':');
        Temp := RequestPath + '.' + ID + '.tmp';
        if KeepProfiles.Checked then Profiles := 'keep' else Profiles := 'pending';
        if FileExists(Temp) or not SaveStringToFile(Temp, ID + #13#10 + ThemeKey + #13#10 + Profiles + #13#10, False) then exit;
        if not MoveFileEx(Temp, RequestPath, 9) then
        begin
            DeleteFile(Temp);
            exit;
        end;
    end;
    ChoicesSaved := True;
    Result := 'Could not create ' + LinkName(True) + '. Check for an unrelated shortcut.';
    if DesktopLink.Checked and not SaveLink(True) then exit;
    Result := 'Could not create ' + LinkName(False) + '. Check for an unrelated shortcut.';
    if MenuLink.Checked and not SaveLink(False) then exit;
    Result := '';
end;

procedure CurStepChanged(Step: TSetupStep);
var
    Problem: String;
begin
    if (Step <> ssPostInstall) or IsAdminInstallMode then exit;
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

function NextButtonClick(Page: Integer): Boolean;
var
    Problem: String;
    Code, Status: Integer;
begin
    Result := True;
    if IsAdminInstallMode then exit;
    if Page = ModePage.ID then SelectFolder
    else if Page = FolderPage.ID then
    begin
        Target := FinalPath(Folder.Text);
        Problem := CheckTarget(False);
        if Problem = '' then
        begin
            SelectDefaults;
            if IsPortable then WizardForm.DirEdit.Text := Target
            else WizardForm.DirEdit.Text := ExpandConstant('{tmp}');
        end;
    end
    else if Page = LinkPage.ID then
    begin
        Desktop[SelectedMode] := DesktopLink.Checked;
        Menu[SelectedMode] := MenuLink.Checked;
    end
    else if (Page = wpReady) and IsPortable then
        Problem := CheckTarget(True)
    else if Page = wpReady then
    begin
        Problem := CheckTarget(False);
        if Problem = '' then
        begin
            Code := InstallForAllUsers(WizardForm.Handle, ExpandConstant('{srcexe}'), Target, Status);
            if Code = 1223 then Problem := 'Administrator approval was cancelled.'
            else if Code <> 0 then Problem := SysErrorMessage(Code)
            else if Status = 1 then Problem := 'Windows could not start the administrative stage. Retry or go back to choose a portable copy.'
            else if Status <> 0 then Problem := 'Installation stopped (exit code ' + IntToStr(Status) +
                '). Close Claw or go back and choose a protected folder such as Program Files.'
            else if not FileExists(AddBackslash(Target) + 'Claw.exe') or
                not FileExists(AddBackslash(Target) + Marker) then Problem := 'Could not verify the installed copy.';

            if Problem <> '' then WizardForm.NextButton.Caption := '&Retry';
        end;
    end;
    Result := Problem = '';
    if not Result then MsgBox(Problem, mbError, MB_OK);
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

function BackButtonClick(Page: Integer): Boolean;
begin
    if Page = LinkPage.ID then
    begin
        Desktop[SelectedMode] := DesktopLink.Checked;
        Menu[SelectedMode] := MenuLink.Checked;
    end;
    Result := True;
end;

procedure CurPageChanged(Page: Integer);
var
    Action: String;
begin
    if IsAdminInstallMode then exit;
    if Page = LicensePage then
    begin
        WizardForm.BackButton.Caption := '< &Back';
        WizardForm.NextButton.Caption := '&Next >';
    end
    else if Page = wpReady then
    begin
        if IsPortable then
        begin
            WizardForm.PageNameLabel.Caption := 'Ready to Extract';
            WizardForm.NextButton.Caption := '&Extract';
        end;
    end
    else if (Page = wpInstalling) and IsPortable then
    begin
        WizardForm.PageNameLabel.Caption := 'Extracting';
        WizardForm.PageDescriptionLabel.Caption := 'Extracting the portable copy of Claw...';
    end
    else if Page = wpFinished then
    begin
        if not UserReady then Action := 'Personal setup was incomplete. Finish will leave Claw closed.'
        else if ConfigureNow.Checked then Action := 'Click Finish to launch Claw and open Game Profiles.'
        else if ConfigureLater.Checked then Action := 'Finish will leave Claw closed. Game Profiles will open the first time you start Claw.'
        else Action := 'Finish will leave Claw closed and keep your configuration.';
        WizardForm.FinishedHeadingLabel.Caption := 'Claw is ready';
        WizardForm.FinishedLabel.Caption := 'Claw ' + '{#Version}' + ' is available in' + #13#10#13#10 +
            Target + #13#10#13#10 + Action;
        WizardForm.FinishedLabel.AdjustHeight;
    end;
end;

procedure DeinitializeSetup;
var
    Error: Integer;
begin
    if not IsAdminInstallMode and UserReady and ConfigureNow.Checked then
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
