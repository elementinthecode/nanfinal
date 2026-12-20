#include <Geode/Geode.hpp>
#include <Geode/modify/PauseLayer.hpp>
#include <Geode/ui/Popup.hpp>
#include <Geode/utils/file.hpp>
#include <Geode/utils/async.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>
#include <unordered_map>

#ifdef GEODE_IS_WINDOWS
#include <Windows.h>
#endif

using namespace geode::prelude;

namespace {
	// 0 = running, 1 = done, 2 = failed
	struct ExtractState {
		std::atomic<int> status{ 0 };
	};

	std::unordered_map<std::string, std::shared_ptr<ExtractState>> g_jobs;

	std::string frameFile(std::string const& dir, int n) {
		return fmt::format("{}/{:06d}.jpg", dir, n);
	}

	bool fileExists(std::string const& p) {
		std::error_code ec;
		return std::filesystem::exists(std::filesystem::path(p), ec);
	}

	int runFfmpeg(std::string const& video, std::string const& dir) {
#ifdef GEODE_IS_WINDOWS
		std::string cmd = fmt::format(
			"ffmpeg -y -i \"{}\" -vf scale=960:-2 -fps_mode passthrough -q:v 5 \"{}/%06d.jpg\"",
			video, dir
		);
		STARTUPINFOA si{};
		si.cb = sizeof(si);
		PROCESS_INFORMATION pi{};
		if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
			return -1;
		}
		WaitForSingleObject(pi.hProcess, INFINITE);
		DWORD code = 1;
		GetExitCodeProcess(pi.hProcess, &code);
		CloseHandle(pi.hProcess);
		CloseHandle(pi.hThread);
		return static_cast<int>(code);
#else
		return -1;
#endif
	}
}

class FrameViewer : public geode::Popup {
protected:
	std::string m_dir;
	std::shared_ptr<ExtractState> m_job;
	int m_count = 0;
	int m_cur = 0;
	int m_probe = 0;
	bool m_ready = false;
	bool m_playing = false;
	float m_accum = 0.f;
	float m_poll = 1.f;
	std::string m_lastPath;
	CCSprite* m_frame = nullptr;
	CCLabelBMFont* m_status = nullptr;
	Slider* m_slider = nullptr;
	ButtonSprite* m_playSpr = nullptr;

	bool init(std::string const& video) {
		if (!Popup::init(480.f, 300.f)) return false;

		m_status = CCLabelBMFont::create("", "bigFont.fnt");
		m_status->setScale(0.45f);
		m_mainLayer->addChildAtPosition(m_status, Anchor::Center);

		m_slider = Slider::create(this, menu_selector(FrameViewer::onSlider), 1.f);
		m_slider->setScale(1.5f);
		m_mainLayer->addChildAtPosition(m_slider, Anchor::Center, { 0.f, -105.f });

		auto addBtn = [&](char const* text, int tag, float x) {
			auto spr = ButtonSprite::create(text);
			spr->setScale(0.6f);
			auto btn = CCMenuItemSpriteExtra::create(spr, this, menu_selector(FrameViewer::onStep));
			btn->setTag(tag);
			m_buttonMenu->addChildAtPosition(btn, Anchor::Center, { x, -132.f });
		};
		addBtn("-10", -10, -130.f);
		addBtn("<", -1, -70.f);
		addBtn(">", 1, 70.f);
		addBtn("+10", 10, 130.f);

		m_playSpr = ButtonSprite::create("Play");
		m_playSpr->setScale(0.6f);
		auto playBtn = CCMenuItemSpriteExtra::create(m_playSpr, this, menu_selector(FrameViewer::onPlay));
		m_buttonMenu->addChildAtPosition(playBtn, Anchor::Center, { 0.f, -132.f });

		// cache folder per video
		std::error_code ec;
		auto size = std::filesystem::file_size(std::filesystem::path(video), ec);
		auto key = fmt::format("{:x}", std::hash<std::string>{}(video + std::to_string(size)));
		auto base = std::string(Mod::get()->getSaveDir().string());
		m_dir = fmt::format("{}/frames/{}", base, key);
		std::filesystem::create_directories(std::filesystem::path(m_dir), ec);

		if (fileExists(m_dir + "/done.txt")) {
			m_job = std::make_shared<ExtractState>();
			m_job->status = 1;
		} else {
			auto it = g_jobs.find(key);
			if (it != g_jobs.end() && it->second->status == 0) {
				m_job = it->second;
			} else {
				m_job = std::make_shared<ExtractState>();
				g_jobs[key] = m_job;
				std::thread([job = m_job, video, dir = m_dir]() {
					int code = runFfmpeg(video, dir);
					if (code == 0) {
						std::ofstream(dir + "/done.txt") << "ok";
						job->status = 1;
					} else {
						job->status = 2;
					}
				}).detach();
			}
		}

		this->scheduleUpdate();
		return true;
	}

	void showFrame(int i, bool moveSlider = true) {
		if (m_count <= 0) return;
		m_cur = std::clamp(i, 0, m_count - 1);

		auto path = frameFile(m_dir, m_cur + 1);
		auto sprite = CCSprite::create(path.c_str());
		if (!sprite) return;

		if (m_frame) m_frame->removeFromParent();
		if (!m_lastPath.empty()) {
			CCTextureCache::sharedTextureCache()->removeTextureForKey(m_lastPath.c_str());
		}
		m_lastPath = path;

		auto sz = sprite->getContentSize();
		sprite->setScale(std::min(400.f / sz.width, 225.f / sz.height));
		m_mainLayer->addChildAtPosition(sprite, Anchor::Center, { 0.f, 25.f });
		m_frame = sprite;

		if (moveSlider && m_slider && m_count > 1) {
			m_slider->setValue(static_cast<float>(m_cur) / static_cast<float>(m_count - 1));
		}
	}

	void onSlider(CCObject* sender) {
		if (!m_ready) return;
		float v = static_cast<SliderThumb*>(sender)->getValue();
		showFrame(static_cast<int>(std::round(v * (m_count - 1))), false);
	}

	void onStep(CCObject* sender) {
		if (!m_ready) return;
		m_playing = false;
		m_playSpr->setString("Play");
		showFrame(m_cur + static_cast<CCNode*>(sender)->getTag());
	}

	void onPlay(CCObject*) {
		if (!m_ready) return;
		if (m_cur >= m_count - 1) showFrame(0);
		m_playing = !m_playing;
		m_playSpr->setString(m_playing ? "Pause" : "Play");
	}

	void update(float dt) override {
		if (!m_ready) {
			if (!m_job) return;
			m_poll += dt;
			if (m_poll < 0.3f) return;
			m_poll = 0.f;

			while (fileExists(frameFile(m_dir, m_probe + 1))) m_probe++;

			int status = m_job->status;
			if (status == 1) {
				m_count = m_probe;
				if (m_count <= 0) {
					m_status->setString("No frames found.");
					m_job = nullptr;
					return;
				}
				m_ready = true;
				m_status->setString("");
				showFrame(0);
			} else if (status == 2) {
				m_status->setString("ffmpeg failed. Install it with: winget install ffmpeg");
				m_job = nullptr;
			} else {
				m_status->setString(fmt::format("Extracting frames... {}", m_probe).c_str());
			}
			return;
		}

		if (m_playing) {
			m_accum += dt;
			int steps = static_cast<int>(m_accum * 60.f);
			if (steps > 0) {
				m_accum -= static_cast<float>(steps) / 60.f;
				showFrame(m_cur + steps);
				if (m_cur >= m_count - 1) {
					m_playing = false;
					m_playSpr->setString("Play");
				}
			}
		}
	}

public:
	static FrameViewer* create(std::string const& video) {
		auto ret = new FrameViewer();
		if (ret->init(video)) {
			ret->autorelease();
			return ret;
		}
		delete ret;
		return nullptr;
	}
};

class $modify(NaNPauseLayer, PauseLayer) {
	void customSetup() {
		PauseLayer::customSetup();

		auto spr = ButtonSprite::create("NaN");
		auto btn = CCMenuItemSpriteExtra::create(
			spr, this, menu_selector(NaNPauseLayer::onNaN)
		);

		auto menu = CCMenu::create();
		menu->addChild(btn);

		auto winSize = CCDirector::get()->getWinSize();
		menu->setPosition({ winSize.width - 50.f, 40.f });
		this->addChild(menu);
	}

	void onNaN(CCObject*) {
		auto path = std::string(Mod::get()->getSettingValue<asp::fs::Path>("video-path").string());

		// no video chosen yet: ask for one, then open it
		if (path.empty()) {
			async::spawn(
				file::pick(file::PickMode::OpenFile, {}),
				[](Result<std::optional<asp::fs::Path>> result) {
					if (!result.isOk()) return;
					auto picked = result.unwrap();
					if (!picked) return;
					Mod::get()->setSettingValue<asp::fs::Path>("video-path", *picked);
					if (auto viewer = FrameViewer::create(std::string(picked->string()))) {
						viewer->show();
					}
				}
			);
			return;
		}

		if (auto viewer = FrameViewer::create(path)) {
			viewer->show();
		}
	}
};
