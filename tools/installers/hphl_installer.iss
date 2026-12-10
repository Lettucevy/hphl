; ==============================================================================
; HP-HL SDK Official Windows Installer Script (Inno Setup 6)
; High Performance and High Level Language
; ==============================================================================

#define MyAppName "HP-HL SDK & IDE"
#define MyAppVersion "1.8.0-dev"
#define MyIdeVersion "pre-release v0.2"
#define MyAppPublisher "HP-HL Team"
#define MyAppURL "https://hphl.dev"
#define MyAppSupportURL "https://hphl.dev/docs"
#define MyAppUpdatesURL "https://hphl.dev/download"
#define MyAppExeName "hphlc.exe"

[Setup]
AppId={{8B49B15F-2D38-4AE8-B39C-B5C4AE463876}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
AppPublisherURL={#MyAppURL}
AppSupportURL={#MyAppSupportURL}
AppUpdatesURL={#MyAppUpdatesURL}
DefaultDirName=C:\HPHL
DefaultGroupName=HP-HL
AllowNoIcons=yes
LicenseFile=..\..\LICENSE
OutputDir=..\..\dist
OutputBaseFilename=hphl-setup-v1.8.0-dev-windows-x64
SetupIconFile=..\..\assets\Hphl-IDE.ico
; WizardImageFile / WizardSmallImageFile opcionais
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
ChangesEnvironment=yes
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog commandline
UninstallDisplayIcon={app}\assets\Hphl-IDE.ico

[Languages]
Name: "brazilianportuguese"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"
Name: "english"; MessagesFile: "compiler:Default.isl"
Name: "spanish"; MessagesFile: "compiler:Languages\Spanish.isl"

[CustomMessages]
brazilianportuguese.CompCore=Compilador Core (hphlc) e Runtime Nativo (Obrigatório)
brazilianportuguese.CompIde=HP-HL IDE {#MyIdeVersion} (IDE Nativa Vulkan 1.3 / DX11)
brazilianportuguese.CompPackages=Pacotes Oficiais (vulkan, imgui, skia, window, math3d, audio, net, sql, tensor, nn) [Opcional]
brazilianportuguese.CompVsCode=Extensão oficial para Visual Studio Code / Cursor
brazilianportuguese.CompExamples=Exemplos de Código e Demonstrações
brazilianportuguese.CompDocs=Documentação Técnica Oficial
brazilianportuguese.TaskEnvPath=Adicionar pasta bin do HP-HL ao PATH do sistema/usuário
brazilianportuguese.TaskEnvHome=Definir variável de ambiente HPHL_HOME
brazilianportuguese.TaskAssoc=Associar arquivos de código-fonte (.hphl) à HP-HL IDE {#MyIdeVersion}
brazilianportuguese.TaskDesktopIde=Criar atalho na Área de Trabalho para HP-HL IDE {#MyIdeVersion}
brazilianportuguese.TaskDownloadPkgs=Baixar/atualizar pacotes oficiais direto do GitHub (Lettucevy/hphl)
brazilianportuguese.TaskInstallExt=Instalar extensão automaticamente no VS Code / Cursor detectado
brazilianportuguese.DownloadingPkgs=Baixando pacotes oficiais do GitHub (Lettucevy/hphl)...
brazilianportuguese.InstallingExt=Instalando extensão oficial no Visual Studio Code...
brazilianportuguese.RunIde=Abrir HP-HL IDE {#MyIdeVersion}
brazilianportuguese.RunVerify=Executar 'hphlc --version' para verificar a instalação

english.CompCore=Core Compiler (hphlc) and Native Runtime (Required)
english.CompIde=HP-HL IDE {#MyIdeVersion} (Native Vulkan 1.3 / DX11 IDE)
english.CompPackages=Official Packages (vulkan, imgui, skia, window, math3d, audio, net, sql, tensor, nn) [Optional]
english.CompVsCode=Official Visual Studio Code / Cursor Extension
english.CompExamples=Code Examples and Demos
english.CompDocs=Official Technical Documentation
english.TaskEnvPath=Add HP-HL bin folder to system/user PATH
english.TaskEnvHome=Set HPHL_HOME environment variable
english.TaskAssoc=Associate .hphl source code files with HP-HL IDE {#MyIdeVersion}
english.TaskDesktopIde=Create Desktop shortcut for HP-HL IDE {#MyIdeVersion}
english.TaskDownloadPkgs=Download/update official packages directly from GitHub (Lettucevy/hphl)
english.TaskInstallExt=Automatically install extension into detected VS Code / Cursor
english.DownloadingPkgs=Downloading official packages from GitHub (Lettucevy/hphl)...
english.InstallingExt=Installing official extension into Visual Studio Code...
english.RunIde=Launch HP-HL IDE {#MyIdeVersion}
english.RunVerify=Run 'hphlc --version' to verify installation

spanish.CompCore=Compilador Principal (hphlc) y Runtime Nativo (Requerido)
spanish.CompIde=HP-HL IDE {#MyIdeVersion} (IDE Nativo Vulkan 1.3 / DX11)
spanish.CompPackages=Paquetes Oficiales (vulkan, imgui, skia, window, math3d, audio, net, sql, tensor, nn) [Opcional]
spanish.CompVsCode=Extensión oficial para Visual Studio Code / Cursor
spanish.CompExamples=Ejemplos de Código y Demostraciones
spanish.CompDocs=Documentación Técnica Oficial
spanish.TaskEnvPath=Agregar carpeta bin de HP-HL al PATH del sistema/usuario
spanish.TaskEnvHome=Establecer la variable de entorno HPHL_HOME
spanish.TaskAssoc=Asociar archivos de código fuente (.hphl) con HP-HL IDE {#MyIdeVersion}
spanish.TaskDesktopIde=Crear acceso directo en el Escritorio para HP-HL IDE {#MyIdeVersion}
spanish.TaskDownloadPkgs=Descargar/actualizar paquetes oficiales desde GitHub (Lettucevy/hphl)
spanish.TaskInstallExt=Instalar extensión automáticamente en VS Code / Cursor detectado
spanish.DownloadingPkgs=Descargando paquetes oficiales desde GitHub (Lettucevy/hphl)...
spanish.InstallingExt=Instalando extensión oficial en Visual Studio Code...
spanish.RunIde=Abrir HP-HL IDE {#MyIdeVersion}
spanish.RunVerify=Ejecutar 'hphlc --version' para verificar la instalación

[Components]
Name: "core"; Description: "{cm:CompCore}"; Types: full compact custom; Flags: fixed
Name: "ide"; Description: "{cm:CompIde}"; Types: full custom
Name: "packages"; Description: "{cm:CompPackages}"; Types: full custom
Name: "vscode"; Description: "{cm:CompVsCode}"; Types: full custom
Name: "examples"; Description: "{cm:CompExamples}"; Types: full custom
Name: "docs"; Description: "{cm:CompDocs}"; Types: full custom

[Tasks]
Name: "envPath"; Description: "{cm:TaskEnvPath}"; GroupDescription: "Configurações de Ambiente:"; Flags: checkedonce
Name: "envHome"; Description: "{cm:TaskEnvHome}"; GroupDescription: "Configurações de Ambiente:"; Flags: checkedonce
Name: "assocHphl"; Description: "{cm:TaskAssoc}"; GroupDescription: "Associações de Arquivo:"; Flags: checkedonce
Name: "desktopIde"; Description: "{cm:TaskDesktopIde}"; GroupDescription: "Atalhos:"; Components: ide; Flags: checkedonce
Name: "downloadPkgs"; Description: "{cm:TaskDownloadPkgs}"; GroupDescription: "Pacotes (GitHub):"; Flags: unchecked
Name: "installVscodeExt"; Description: "{cm:TaskInstallExt}"; GroupDescription: "Integração com Editores:"; Components: vscode

[Files]
Source: "..\..\compiler\bin\hphlc.exe"; DestDir: "{app}\bin"; Flags: ignoreversion; Components: core
Source: "..\..\runtime\*"; DestDir: "{app}\runtime"; Flags: ignoreversion recursesubdirs createallsubdirs; Components: core
Source: "..\..\compiler\src\runtime\*"; DestDir: "{app}\runtime\include"; Flags: ignoreversion recursesubdirs createallsubdirs; Components: core
Source: "install_packages.ps1"; DestDir: "{app}\tools"; Flags: ignoreversion; Components: core
Source: "..\..\ide\HPHL_IDE.exe"; DestDir: "{app}\ide"; Flags: ignoreversion; Components: ide
Source: "..\..\ide\cimgui.dll"; DestDir: "{app}\ide"; Flags: ignoreversion; Components: ide
Source: "..\..\ide\remixicon.ttf"; DestDir: "{app}\ide"; Flags: ignoreversion; Components: ide
Source: "..\..\ide\HphlFile.ico"; DestDir: "{app}\ide"; Flags: ignoreversion; Components: ide
Source: "..\..\ide\register_assoc.ps1"; DestDir: "{app}\ide"; Flags: ignoreversion; Components: ide
Source: "..\..\packages\*"; DestDir: "{app}\packages"; Excludes: "*\native\_build\*,*\native\build\*,*\native\cimgui\*,*\native\NRD\*,*.obj,*.pdb,*.tlog,*.o,*.tmp,*.ilk,*.recipe"; Flags: ignoreversion recursesubdirs createallsubdirs; Components: packages
Source: "..\..\examples\*"; DestDir: "{app}\examples"; Flags: ignoreversion recursesubdirs createallsubdirs; Components: examples
Source: "..\..\docs\*"; DestDir: "{app}\docs"; Excludes: "*DOCSLOCAIS*,*.bak,*.tmp"; Flags: ignoreversion recursesubdirs createallsubdirs; Components: docs
Source: "..\..\editors\vscode\hphl-1.0.0.vsix"; DestDir: "{app}\editors\vscode"; Flags: ignoreversion skipifsourcedoesntexist; Components: vscode
Source: "..\..\editors\vscode\install_extension.bat"; DestDir: "{app}\editors\vscode"; Flags: ignoreversion; Components: vscode
Source: "..\..\editors\vscode\install_extension.ps1"; DestDir: "{app}\editors\vscode"; Flags: ignoreversion; Components: vscode
Source: "..\..\assets\*"; DestDir: "{app}\assets"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\..\README.md"; DestDir: "{app}"; Flags: ignoreversion isreadme
Source: "..\..\LICENSE"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\HP-HL IDE {#MyIdeVersion}"; Filename: "{app}\ide\HPHL_IDE.exe"; WorkingDir: "{app}\ide"; IconFilename: "{app}\assets\Hphl-IDE.ico"; Components: ide
Name: "{autodesktop}\HP-HL IDE {#MyIdeVersion}"; Filename: "{app}\ide\HPHL_IDE.exe"; WorkingDir: "{app}\ide"; IconFilename: "{app}\assets\Hphl-IDE.ico"; Components: ide; Tasks: desktopIde
Name: "{group}\Baixar / Atualizar Pacotes (GitHub)"; Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\tools\install_packages.ps1"" -TargetDir ""{app}\packages"""
Name: "{group}\HP-HL Documentation"; Filename: "{app}\docs\index.md"; Components: docs
Name: "{group}\Install VS Code Extension"; Filename: "{app}\editors\vscode\install_extension.bat"; Components: vscode
Name: "{group}\HP-HL Website"; Filename: "{#MyAppURL}"
Name: "{group}\{cm:UninstallProgram,{#MyAppName}}"; Filename: "{uninstallexe}"

[Registry]
; HPHL_HOME
Root: HKA; Subkey: "Environment"; ValueType: string; ValueName: "HPHL_HOME"; ValueData: "{app}"; Flags: uninsdeletevalue; Tasks: envHome

; Associacao .hphl -> HP-HL IDE pre-release v0.2
Root: HKA; Subkey: "Software\Classes\.hphl"; ValueType: string; ValueName: ""; ValueData: "HPHLIDE.Document"; Flags: uninsdeletevalue; Tasks: assocHphl
Root: HKA; Subkey: "Software\Classes\HPHLIDE.Document"; ValueType: string; ValueName: ""; ValueData: "HP-HL Source File"; Flags: uninsdeletekey; Tasks: assocHphl
Root: HKA; Subkey: "Software\Classes\HPHLIDE.Document\DefaultIcon"; ValueType: string; ValueName: ""; ValueData: "{app}\assets\HphlFile.ico,0"; Tasks: assocHphl
Root: HKA; Subkey: "Software\Classes\HPHLIDE.Document\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\ide\HPHL_IDE.exe"" ""%1"""; Tasks: assocHphl

[Run]
Filename: "powershell.exe"; Parameters: "-NoProfile -ExecutionPolicy Bypass -File ""{app}\tools\install_packages.ps1"" -TargetDir ""{app}\packages"""; Flags: runhidden; Tasks: downloadPkgs; StatusMsg: "{cm:DownloadingPkgs}"
Filename: "cmd.exe"; Parameters: "/c code --install-extension ""{app}\editors\vscode\hphl-1.0.0.vsix"""; Flags: runhidden; Tasks: installVscodeExt; StatusMsg: "{cm:InstallingExt}"
Filename: "{app}\ide\HPHL_IDE.exe"; WorkingDir: "{app}\ide"; Flags: nowait postinstall skipifsilent; Description: "{cm:RunIde}"; Components: ide
Filename: "{app}\bin\hphlc.exe"; Parameters: "--version"; Flags: nowait postinstall skipifsilent unchecked; Description: "{cm:RunVerify}"

[Code]
procedure AddToPath(Param: string);
var
  OrigPath: string;
begin
  if not RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath) then
    OrigPath := '';

  if Pos(UpperCase(Param), UpperCase(OrigPath)) = 0 then
  begin
    if (Length(OrigPath) > 0) and (Copy(OrigPath, Length(OrigPath), 1) <> ';') then
      OrigPath := OrigPath + ';';
    OrigPath := OrigPath + Param;
    RegWriteStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath);
  end;
end;

procedure RemoveFromPath(Param: string);
var
  OrigPath: string;
  P, L: Integer;
begin
  if RegQueryStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath) then
  begin
    P := Pos(UpperCase(Param), UpperCase(OrigPath));
    if P > 0 then
    begin
      L := Length(Param);
      Delete(OrigPath, P, L);
      StringChange(OrigPath, ';;', ';');
      if (Length(OrigPath) > 0) and (Copy(OrigPath, Length(OrigPath), 1) = ';') then
        Delete(OrigPath, Length(OrigPath), 1);
      if (Length(OrigPath) > 0) and (Copy(OrigPath, 1, 1) = ';') then
        Delete(OrigPath, 1, 1);
      RegWriteStringValue(HKEY_CURRENT_USER, 'Environment', 'Path', OrigPath);
    end;
  end;
end;

procedure CurStepChanged(CurStep: TSetupStep);
begin
  if CurStep = ssPostInstall then
  begin
    if WizardIsTaskSelected('envPath') then
      AddToPath(ExpandConstant('{app}\bin'));
  end;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  if CurUninstallStep = usUninstall then
  begin
    RemoveFromPath(ExpandConstant('{app}\bin'));
  end;
end;
