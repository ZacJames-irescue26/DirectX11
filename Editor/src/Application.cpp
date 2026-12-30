#include "Gamepch.h"
#include "Application.h"
#include "ImGui/imgui.h"
#include "ImGui/imgui_impl_win32.h"
#include "ImGui/imgui_impl_dx11.h"

#include <format>
#include "InputElements.h"
#include "src/Utils.h"
#include "Scripting/SciptMouse.h"
#include "Scripting/ScriptController.h"
#include "Graphics/LoadLightsFromScene.h"
#include <cstring>


void Application::Initialize(HINSTANCE hInstance, std::string window_title, std::string window_class, int width, int height)
{
	Engine::Project::SetEditorRoot("Editor");
	Engine::Project::SetProjectRoot("Game");
	EngineInit::Initialize(hInstance, window_title, window_class, width, height);
	windowWidth = width;
	windowHeight = height;
}

void Application::OnCreate()
{

    Engine::JobSystem::Initialize();
	Engine::JobSystem::Dispatch(1,1,[this](JobDispatchArgs args){InitializeShaders();});
	Engine::JobSystem::Wait();
	////Initialize Constant Buffer(s)
	//HRESULT hr = this->constantBuffer.Initialize(gfx.GetDevice(), gfx.GetDeviceContext());
	//COM_ERROR_IF_FAILED(hr, "Failed to initialize constant buffer.");

	
	COM_ERROR_IF_FAILED(this->floorConstantBuffer.Initialize(gfx.GetDevice(), gfx.GetDeviceContext()), "Failed to initialize constant buffer.");
	COM_ERROR_IF_FAILED(this->AnimatedConstantBuffer.Initialize(gfx.GetDevice(), gfx.GetDeviceContext()), "Failed to initialize constant buffer.");
	m_Scene = nullptr;
	auto newscene = std::make_unique<Scene>();
	m_Scene = std::move(newscene);

	
	gfx.camera.SetPosition(0.0,3.0,0.0);
	auto newDebugRenderer = std::make_unique<Engine::DebugRenderer>();
	m_DebugRenderer = std::move(newDebugRenderer);

	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {m_DebugRenderer->Initialize(gfx.GetDevice(), gfx.GetDeviceContext()); Engine::DebugRenderer::Set(m_DebugRenderer.get()); });
	
	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {m_BRDFPass.Initialize(gfx.device.Get()); });
	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {m_HDRIPass.Initialize(gfx.GetDevice(), gfx.GetDeviceContext()); });
	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {m_GBuffer.Initialize(gfx.GetDevice()); });
	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {m_IrradianceConvolution.Initialize(gfx.GetDevice(), gfx.GetDeviceContext()); });
	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {m_LightingPass.Initialize(gfx.GetDevice(), gfx.GetDeviceContext()); });
	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {m_Prefiltering.Initialize(gfx.GetDevice(), gfx.GetDeviceContext()); });
	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {m_ShadowPass.Initialize(gfx.GetDevice(), gfx.GetDeviceContext()); });
	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {
	    if (!m_RTShadowPass.Initialize(gfx.GetDevice(), gfx.GetDeviceContext()))
		     ErrorLogger::Log("Failed to initialize ray traced shadow pass (is RayTracedShadows_c.cso built?)");});

	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {
	    if (!m_DDGI.Initialize(gfx.GetDevice(), gfx.GetDeviceContext()))
		    ErrorLogger::Log("Failed to initialize DDGI pass (are DDGITrace_c.cso / DDGIBlend_c.cso built?)");});

	Engine::JobSystem::Wait();

	Engine::JobSystem::Dispatch(1, 1, [this](JobDispatchArgs args) {	
	    std::filesystem::path fullPath =
		Engine::Project::ResolveAssetPath("Scene/TestScene1.DOE");
		m_Scene->LoadScene(fullPath.string()); 
	    m_Scene->InitializeRuntimeResources(gfx.GetDevice(), gfx.GetDeviceContext(), AnimatedConstantBuffer, floorConstantBuffer);

	ProbeVolumeDesc sponzaProbes = {};

	AABB SceneAABB = m_Scene->GetSceneAABB();

	sponzaProbes.Min = SceneAABB.Minf();
	sponzaProbes.Max = SceneAABB.Maxf();
	sponzaProbes.Spacing = 10.f;       // was 20 - denser grid = less blocky GI
	sponzaProbes.CaptureRadius = 30.0f; // keep > spacing so neighbouring probes overlap

	// Start the grid half a cell inside the bounds so the bottom layer floats above
	// the floor (and the edge layers sit inside the walls' bounds) instead of lying
	// on/in the geometry.
	sponzaProbes.Min.x += sponzaProbes.Spacing * 0.5f;
	sponzaProbes.Min.y += sponzaProbes.Spacing * 0.5f;
	sponzaProbes.Min.z += sponzaProbes.Spacing * 0.5f;

	//m_Probes = CreateProbeGrid(sponzaProbes);
	{
	//	uint32_t cx, cy, cz;
	//	GetProbeGridCounts(sponzaProbes, cx, cy, cz);
	//	m_LightingPass.SetProbeGrid(sponzaProbes.Min, sponzaProbes.Spacing, cx, cy, cz);
	}
	
		});
	//m_ProbeCubemap.Initialize(gfx.GetDevice(), gfx.GetDeviceContext(), 64, m_Probes);
	
	
	m_SceneHierarchyPanel = std::make_unique<Editor::SceneHierarchyPanel>(m_Scene.get(), gfx.device.Get(), gfx.deviceContext.Get(), &floorConstantBuffer, &AnimatedConstantBuffer);




}

void Application::InitializeShaders()
{


}
void Application::OnUpdate()
{

	Engine::ScriptInput::SetKeyboard(&this->keyboard);
	Engine::ScriptMouse::SetMouse(&mouse);
	Engine::ScriptController::SetController(&controller);
	while (this->ProcessMessages() == true && m_IsRunning)
	{	
		float dtMs = timer.GetMilisecondsElapsed();
		float dt = dtMs * 0.001f;
		timer.Restart();
		this->Update();
		m_Scene->UpdateScene(dt);
		Engine::DebugRenderer::Get()->Update(dt);
		this->RenderFrame();
		if (m_Scene->IsPlaying())
		{
			controller.Update();
			m_Scene->UpdateWorldTransforms();
			m_Scene->UpdateRuntimeCamera(gfx);
			m_Scene->UpdateAgents(dt);  
			m_Scene->UpdatePhysicsTransforms();
			m_Scene->PlayUpdate(dt);
			m_Scene->FlushDestroyedEntities();

			mouse.EndFrame();
		}


		const float cameraSpeed = 5.0f;
		
		if (!m_Scene->IsPlaying())
		{
			if (keyboard.KeyIsPressed('W'))
			{
				this->gfx.camera.AdjustPosition(this->gfx.camera.GetForwardVector() * cameraSpeed * dt);
			}
			if (keyboard.KeyIsPressed('S'))
			{
				this->gfx.camera.AdjustPosition(this->gfx.camera.GetBackwardVector() * cameraSpeed * dt);
			}
			if (keyboard.KeyIsPressed('A'))
			{
				this->gfx.camera.AdjustPosition(this->gfx.camera.GetLeftVector() * cameraSpeed * dt);
			}
			if (keyboard.KeyIsPressed('D'))
			{
				this->gfx.camera.AdjustPosition(this->gfx.camera.GetRightVector() * cameraSpeed * dt);
			}
			if (keyboard.KeyIsPressed(VK_SPACE))
			{
				this->gfx.camera.AdjustPosition(0.0f, cameraSpeed * dt, 0.0f);
			}
			if (keyboard.KeyIsPressed(VK_CONTROL))
			{
				this->gfx.camera.AdjustPosition(0.0f, -cameraSpeed * dt, 0.0f);
			}
		}
		/*if (keyboard.KeyIsPressed('Z'))
		{
			this->gfx.camera.AdjustPosition(0.0f, -cameraSpeed, 0.0f);
		}*/
		if (playercam)
		{
			//PlayerCamera.SetRadius(5.0f);
			//PlayerCamera.HandleInput(MouseX, MouseY);
			//data = PlayerCamera.Update(gameObject.GetPositionFloat3());

		}
	}
}


void Application::BindGBufferPass()
{
	
}
UINT offset = 0;
void Application::RenderToRaytraceToSRV()
{

}
void Application::BindLightingPass()
{


}


void Application::RenderFrame()
{
	//Engine::DebugRenderer::Get()->BeginFrame();
	if (RenderIrradianceandHDRI)
	{
		m_HDRIPass.Draw(&gfx);
		m_IrradianceConvolution.Draw(&gfx, m_HDRIPass.GetSRVRenderTarget()[0]);

		m_Prefiltering.Draw(& gfx, &m_HDRIPass.GetSRVRenderTarget()[0]);
		m_BRDFPass.Draw(&gfx);
		RenderIrradianceandHDRI = false;

	}
	if (generateProbes)
	{
		m_ProbeCubemap.Draw(&gfx, m_Probes, *m_Scene);
		generateProbes = false;
	}
	m_GBuffer.Draw(&gfx, *m_Scene);
	//Square
	m_ShadowPass.Draw(&gfx, *m_Scene);
	//BackgroundCubeMap();
	// Light the surfels with the same directional light the deferred pass uses.
	XMFLOAT3 surfelLightDir = m_ShadowPass.GetLightDir();
	XMFLOAT3 surfelLightColor = m_LightingPass.GetLightColor();
	for (auto ent : m_Scene->GetEntities())
	{
		if (ent->HasComponent<DirectionalLightComponent>())
		{
			auto dl = ent->GetComponent<DirectionalLightComponent>();
			if (dl)
			{
				surfelLightDir = dl->Direction;
				surfelLightColor = dl->Radiance;
			}
			break;
		}
	}
	// Ray-traced sun shadows: traced from the G-buffer along the same light direction
	// the lighting pass uses. The BVH is built on first use / when the scene changes.
	m_RTShadowPass.Draw(&gfx, *m_Scene, m_GBuffer.GetGBufferSRV(), surfelLightDir);
	m_LightingPass.SetRayTracedShadows(
		m_RTShadowPass.IsEnabled() ? m_RTShadowPass.GetShadowMaskSRV() : nullptr,
		m_RTShadowPass.GetDownscale());

	// Ray-traced probe GI, using the same BVH and the same sun as the lighting.
	m_DDGI.Update(&gfx, *m_Scene, m_RTShadowPass, surfelLightDir, surfelLightColor);
	if (m_DDGI.IsActive())
		m_LightingPass.SetDDGI(m_DDGI.GetIrradianceSRV(), m_DDGI.GetDistanceSRV(), m_DDGI.GetVolumeCB());
	else
		m_LightingPass.SetDDGI(nullptr, nullptr, nullptr);

	// Upload point/spot lights now so the surfel GI can bounce them too.
	m_LightingPass.UploadPunctualLights(*m_Scene, gfx.GetDeviceContext());
	//m_ProbeCubemap.LightSurfels(&gfx, m_ShadowPass.GetDirSRV(), m_ShadowPass.GetDirShadowMatrix(), surfelLightDir, surfelLightColor,
	//	m_LightingPass.GetPointLightSRV(), m_LightingPass.GetPointLightCount(),
	//	m_LightingPass.GetSpotLightSRV(), m_LightingPass.GetSpotLightCount());
	//m_ProbeCubemap.NormalizeAndAccumilate(&gfx);
	LightingSRVData data;
	data.IrradianceSRV = m_IrradianceConvolution.GetSRVRenderTarget()[0];
	data.PrefilteringSRV = m_Prefiltering.GetSRVRenderTarget()[0];
	data.BRDFSRV = m_BRDFPass.GetSRVRenderTarget()[0];
	data.HDRIFrameBufferSRV = m_HDRIPass.GetSRVRenderTarget()[0];
	data.DirShadowMapSRV = m_ShadowPass.GetDirSRV();
	data.CascadeShadowMapSRV[0] = m_ShadowPass.GetCascades(0);
	data.CascadeShadowMapSRV[1] = m_ShadowPass.GetCascades(1);
	data.CascadeShadowMapSRV[2] = m_ShadowPass.GetCascades(2);
	data.CascadeShadowMapSRV[3] = m_ShadowPass.GetCascades(3);
	data.ProbesSRV = m_ProbeCubemap.GetProbesSRV();
	m_LightingPass.SetLightMatrixBuffers(m_ShadowPass);
	m_LightingPass.Draw(*m_Scene, &gfx, m_GBuffer.GetGBufferSRV(), data, m_Probes.size());

	if (m_DrawDebug)
	{
		m_Scene->DrawNavMesh();

	}


	Engine::DebugRenderer::Get()->Flush(gfx.GetDeviceContext(), (gfx.camera.GetViewMatrix() * gfx.camera.GetProjectionMatrix()));

	// Start the Dear ImGui frame
	gfx.GetDeviceContext()->OMSetRenderTargets(1, gfx.renderTargetView.GetAddressOf(), nullptr);
	ImGui_ImplDX11_NewFrame();
	ImGui_ImplWin32_NewFrame();
	ImGui::NewFrame();
	//Create ImGui Test Window
	OnImguiRender();
	m_ShadowPass.ImGuiPass();
	m_SceneHierarchyPanel->OnImGuiRender();
	m_LightingPass.ImGuiPass();
	m_RTShadowPass.ImGuiPass();
	m_DDGI.ImGuiPass();
	m_ProbeCubemap.ImGuiPass();
	ImGui::Begin("NavMesh");
	if (ImGui::Button("Generate NavMesh"))
	{
		m_Scene->CreateNavMesh();
	}
	ImGui::End();
	ImGui::Begin("Scene");
	char LightpathBuffer[512] = {};
	strncpy_s(LightpathBuffer, sizeof(LightpathBuffer), m_LightsScene.c_str(), _TRUNCATE);

	if (ImGui::InputText("Light Map File Path", LightpathBuffer, sizeof(LightpathBuffer)))
	{
		m_LightsScene = std::string(LightpathBuffer);
	}
	if (ImGui::Button("Load Lights"))
	{
		LoadLightsFromScene::LoadLights(*m_Scene, Engine::Project::ResolveAssetPath(m_LightsScene).string());
	}
	ImGui::End();
	ImGui::Begin("Settings");
	ImGui::Checkbox("Draw Debug", &m_DrawDebug);
	if (ImGui::Button("GenerateProbes"))
	{
		generateProbes = true;
	}
	
	if (!m_Scene->IsPlaying())
	{
		if (ImGui::Button("Play"))
		{
			m_EditorSaveScene = m_Scene->Copy();
			gfx.Editorcamera = gfx.camera.Clone();
			m_Scene->Play();

		}

	}
	else
	{
		if (ImGui::Button("Stop"))
		{
			m_Scene->Stop();

			gfx.camera = gfx.Editorcamera;

			m_Scene = std::move(m_EditorSaveScene);

			m_Scene->InitializeRuntimeResources(gfx.GetDevice(), gfx.GetDeviceContext(), AnimatedConstantBuffer, floorConstantBuffer);
			m_EditorSaveScene = nullptr;
			m_SceneHierarchyPanel->SetContext(m_Scene.get());
		}
	}
	
	if (ImGui::Button("Reload Scripts"))
	{
		m_Scene->ReloadScript();
	}
	
	
	char pathBuffer[512] = {};
	strncpy_s(pathBuffer, sizeof(pathBuffer), m_GameProjectPath.c_str(), _TRUNCATE);

	if (ImGui::InputText("GameProjectDir", pathBuffer, sizeof(pathBuffer)))
	{
		m_GameProjectPath = std::string(pathBuffer);

		std::filesystem::path enteredPath =
			std::filesystem::absolute(std::filesystem::path(m_GameProjectPath));

		std::filesystem::path projectRoot;

		if (enteredPath.filename() == "Assets")
			projectRoot = enteredPath.parent_path();
		else
			projectRoot = enteredPath;

		std::filesystem::path assetsPath = projectRoot / "Assets";

		if (std::filesystem::exists(assetsPath))
		{
			Engine::Project::SetProjectRoot(projectRoot);
		}
		else
		{
			ErrorLogger::Log("Invalid game project path. Assets folder not found.\n");
		}
		
	}
	
	ImGui::End();


	//Assemble Together Draw Data
	OnImguiRenderViewport();
	ImGui::Render();
	//Render Draw Data
	ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
	auto io = ImGui::GetIO();
	if (io.ConfigFlags & ImGuiConfigFlags_ViewportsEnable)
	{
		ImGui::UpdatePlatformWindows();
		ImGui::RenderPlatformWindowsDefault();
	}

	//m_lightparams.ApplyChanges();

	gfx.Present();
}

void Application::OnImguiRender()
{

	// Note: Switch this to true to enable dockspace
	static bool dockspaceOpen = true;
	static bool opt_fullscreen_persistant = true;
	bool opt_fullscreen = opt_fullscreen_persistant;
	static ImGuiDockNodeFlags dockspace_flags = ImGuiDockNodeFlags_None;

	// We are using the ImGuiWindowFlags_NoDocking flag to make the parent window not dockable into,
	// because it would be confusing to have two docking targets within each others.
	ImGuiWindowFlags window_flags = ImGuiWindowFlags_MenuBar | ImGuiWindowFlags_NoDocking;
	if (opt_fullscreen)
	{
		ImGuiViewport* viewport = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(viewport->Pos);
		ImGui::SetNextWindowSize(viewport->Size);
		ImGui::SetNextWindowViewport(viewport->ID);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
		window_flags |= ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove;
		window_flags |= ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNavFocus;
	}

	// When using ImGuiDockNodeFlags_PassthruCentralNode, DockSpace() will render our background and handle the pass-thru hole, so we ask Begin() to not render a background.
	if (dockspace_flags & ImGuiDockNodeFlags_PassthruCentralNode)
		window_flags |= ImGuiWindowFlags_NoBackground;

	// Important: note that we proceed even if Begin() returns false (aka window is collapsed).
	// This is because we want to keep our DockSpace() active. If a DockSpace() is inactive, 
	// all active windows docked into it will lose their parent and become undocked.
	// We cannot preserve the docking relationship between an active window and an inactive docking, otherwise 
	// any change of dockspace/settings would lead to windows being stuck in limbo and never being visible.
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGui::Begin("DockSpace Demo", &dockspaceOpen, window_flags);
	ImGui::PopStyleVar();

	if (opt_fullscreen)
		ImGui::PopStyleVar(2);

	// DockSpace
	ImGuiIO& io = ImGui::GetIO();
	ImGuiStyle& style = ImGui::GetStyle();
	float minWinSizeX = style.WindowMinSize.x;
	style.WindowMinSize.x = 370.0f;
	if (io.ConfigFlags & ImGuiConfigFlags_DockingEnable)
	{
		ImGuiID dockspace_id = ImGui::GetID("MyDockSpace");
		ImGui::DockSpace(dockspace_id, ImVec2(0.0f, 0.0f), dockspace_flags);
	}

	style.WindowMinSize.x = minWinSizeX;

	if (ImGui::BeginMenuBar())
	{
		if (ImGui::BeginMenu("File"))
		{
			if (ImGui::MenuItem("Open Project...", "Ctrl+O"))
				OpenScene();

			ImGui::Separator();

			if (ImGui::MenuItem("New Scene", "Ctrl+N"))
			{
				m_Scene->ClearScene();

			}

			if (ImGui::MenuItem("Save Scene", "Ctrl+S"))
				SaveScene();

			if (ImGui::MenuItem("Save Scene As...", "Ctrl+Shift+S"))
				SaveSceneAs();

			ImGui::Separator();

			if (ImGui::MenuItem("Exit"))
				m_IsRunning = false;

			ImGui::EndMenu();
		}

		ImGui::EndMenuBar();
	}

	ImGui::End();
}
void Application::SaveScene()
{
	if (!m_EditorScenePath.empty())
		m_Scene->SerializeScene(m_EditorScenePath);
	else
		SaveSceneAs();
}

void Application::SaveSceneAs()
{
	std::string filepath = Utils::SaveFile("DOE Scene (*.DOE)\0*.DOE\0", RenderWindow::GetHWND());
	if (!filepath.empty())
	{
		m_Scene->SerializeScene(filepath);
		m_EditorScenePath = filepath;
	}

}
void Application::OpenScene()
{
	std::string filepath = Utils::OpenFile("DOE Scene (*.DOE)\0*.DOE\0", RenderWindow::GetHWND());
	if (!filepath.empty())
	{
		m_Scene->LoadScene(filepath);
		m_Scene->InitializeRuntimeResources(gfx.GetDevice(), gfx.GetDeviceContext(), AnimatedConstantBuffer, floorConstantBuffer);
	}
}

void Application::OnImguiRenderViewport()
{
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2{ 0, 0 });
	ImGui::Begin("Viewport");
	auto viewportMinRegion = ImGui::GetWindowContentRegionMin();
	auto viewportMaxRegion = ImGui::GetWindowContentRegionMax();
	auto viewportOffset = ImGui::GetWindowPos();
	XMFLOAT2 m_ViewportBounds[2];
	m_ViewportBounds[0] = { viewportMinRegion.x + viewportOffset.x, viewportMinRegion.y + viewportOffset.y };
	m_ViewportBounds[1] = { viewportMaxRegion.x + viewportOffset.x, viewportMaxRegion.y + viewportOffset.y };

	m_ViewportFocused = ImGui::IsWindowFocused();
	m_ViewportHovered = ImGui::IsWindowHovered();

	ImVec2 viewportPanelSize = ImGui::GetContentRegionAvail();
	XMFLOAT2 m_ViewportSize = { viewportPanelSize.x, viewportPanelSize.y };


	ImGui::Image((ImTextureID)m_LightingPass.GetSRVRenderTarget()[0], ImVec2{ m_ViewportSize.x, m_ViewportSize.y }, ImVec2{ 1, 0 }, ImVec2{ 0, 1 });
	ImGui::PopStyleVar();

	ImGui::End();
}

//void Application::ForwardRender()
//{
//	float bgcolor[] = { 0.0f, 0.0f, 0.0f, 1.0f };
//	gfx.ClearView(bgcolor);
//	gfx.SetInputLayout(m_vertexShader.GetInputLayout());
//	gfx.SetTopology(D3D11_PRIMITIVE_TOPOLOGY::D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
//	gfx.SetRasterizerState();
//	gfx.SetDepthStencilState();
//	gfx.SetBlendState();
//	gfx.SetSamplers();
//	gfx.SetVSShader(m_vertexShader.GetShader());
//	gfx.SetPSShader(m_pixelShader.GetShader());
//	gfx.SetPSConstantBuffers(0, 1, lightConstantBuffer.GetAddressOf());
//	gfx.SetPSConstantBuffers(1, 1, CameraInfoConstantBuffer.GetAddressOf());
//	this->lightConstantBuffer.data.dynamicLightColor = light.lightColor;
//	this->lightConstantBuffer.data.dynamicLightStrength = 1000.0f;
//	this->lightConstantBuffer.data.dynamicLightPosition = XMFLOAT3(0.0, 1.5, 0.0);
//	this->lightConstantBuffer.ApplyChanges();
//
//	RVec3 pos = gfx.physicsController.GetPosition(gameObject.GetID());
//	gameObject.SetPosition(pos.GetX(), pos.GetY(), pos.GetZ());
//	if (playercam)
//	{
//		{
//			//this->gameObject.Draw(PlayerCamera.GetViewMatrix() * PlayerCamera.GetProjectionMatrix());
//			floor.Draw(PlayerCamera.GetViewMatrix() * PlayerCamera.GetProjectionMatrix());
//		}
//	}
//	else
//	{
//		{
//			//this->gameObject.Draw(gfx.camera.GetViewMatrix() * gfx.camera.GetProjectionMatrix());
//			floor.Draw(gfx.camera.GetViewMatrix() * gfx.camera.GetProjectionMatrix());
//		}
//
//	}
//}


bool Application::playercam = false;

