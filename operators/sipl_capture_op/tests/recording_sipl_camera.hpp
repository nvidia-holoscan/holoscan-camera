// SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
// SPDX-License-Identifier: Apache-2.0

#pragma once

#include <chrono>
#include <cstdint>
#include <limits>
#include <thread>
#include <utility>
#include <vector>

#include "sipl_capture_op/sipl_capture_service.hpp"

#if defined(NVSIPL_API_MAJOR_VERSION) && (NVSIPL_API_MAJOR_VERSION + 0 >= 2)
namespace nvsipl {

// Record the service's calls; unrelated hardware operations fail rather than silently succeed.
class RecordingSiplCamera : public INvSIPLCamera {
 public:
  class EmptyQueue : public INvSIPLFrameCompletionQueue {
   public:
    SIPLStatus Get(INvSIPLClient::INvSIPLBuffer *&, size_t) override {
      std::this_thread::sleep_for(std::chrono::milliseconds{1});
      return NVSIPL_STATUS_TIMED_OUT;
    }
    size_t GetCount() const override { return 0U; }
  } queue;
  bool fail_start = false;
  class Statistics : public INvSIPLISPStatCustomInterface {
   public:
    IspStatsInfo const *GetIspStatsInfo(
        INvSIPLClient::INvSIPLNvMBuffer const *const &) const noexcept override {
      return nullptr;
    }
  } statistics;
  class Provider : public IInterfaceProvider {
   public:
    explicit Provider(Statistics &stats) : stats_(stats) {}
    Interface *GetInterface(const UUID &) override { return &stats_; }

   private:
    Statistics &stats_;
  } provider{statistics};
  sensorconfig::SensorSystemConfig platform;
  std::vector<std::pair<std::uint32_t, bool>> pipelines;
  std::vector<std::pair<std::uint32_t, INvSIPLClient::ConsumerDesc::OutputType>> images;
  std::uint32_t fail_sensor = std::numeric_limits<std::uint32_t>::max();
  SIPLStatus SetPlatformCfg(PlatformCfg const *const) override { return NVSIPL_STATUS_ERROR; }
  SIPLStatus SetPlatformCfg(PlatformCfg const *const, NvSIPLDeviceBlockQueues &) override {
    return NVSIPL_STATUS_ERROR;
  }
  SIPLStatus SetPlatformCfg(sensorconfig::SensorSystemConfig const &config) override {
    platform = config;
    return NVSIPL_STATUS_OK;
  }
  SIPLStatus SetPipelineCfg(uint32_t const index, NvSIPLPipelineConfiguration const &pipelineCfg,
                            NvSIPLPipelineQueues &queues, uint32_t const) override {
    queues.captureCompletionQueue = &queue;
    queues.isp0CompletionQueue = &queue;
    pipelines.emplace_back(index, pipelineCfg.isp0OutputRequested);
    return index == fail_sensor ? NVSIPL_STATUS_ERROR : NVSIPL_STATUS_OK;
  }
  SIPLStatus RegisterAutoControlPlugin(uint32_t const, PluginType, ISiplControlAuto *const,
                                       std::vector<uint8_t> const &, uint32_t const,
                                       FrameProcessingRate const) override {
    return NVSIPL_STATUS_ERROR;
  }
  SIPLStatus RegisterAutoControlPlugin(uint32_t const, PluginType,
                                       std::vector<ISiplControlAuto *> const &,
                                       std::vector<std::vector<uint8_t>> const &, uint32_t const,
                                       std::vector<FrameProcessingRate> const &) override {
    return NVSIPL_STATUS_ERROR;
  }
  SIPLStatus Init() override { return NVSIPL_STATUS_OK; }
  SIPLStatus SetSensorCharMode(uint32_t const, uint8_t) override { return NVSIPL_STATUS_ERROR; }
  SIPLStatus GetImageAttributes(uint32_t const, INvSIPLClient::ConsumerDesc::OutputType const,
                                NvSciBufAttrList const &, uint32_t const) override {
    return NVSIPL_STATUS_ERROR;
  }
  SIPLStatus ReadEEPROMData(uint32_t const, uint16_t const, uint32_t const,
                            uint8_t *const) override {
    return NVSIPL_STATUS_ERROR;
  }
  SIPLStatus RegisterImages(uint32_t const index,
                            INvSIPLClient::ConsumerDesc::OutputType const outType,
                            std::vector<NvSciBufObj> const &, uint32_t const) override {
    images.emplace_back(index, outType);
    return NVSIPL_STATUS_OK;
  }
  SIPLStatus Start() override { return fail_start ? NVSIPL_STATUS_ERROR : NVSIPL_STATUS_OK; }
  SIPLStatus Stop() override { return NVSIPL_STATUS_OK; }
  SIPLStatus Deinit() override { return NVSIPL_STATUS_ERROR; }
  SIPLStatus GetMaxErrorSize(uint32_t const, size_t &) override { return NVSIPL_STATUS_ERROR; }
  SIPLStatus GetDeserializerErrorInfo(uint32_t const, SIPLErrorDetails *const, bool &,
                                      uint8_t &) override {
    return NVSIPL_STATUS_ERROR;
  }
  SIPLStatus GetModuleErrorInfo(uint32_t const, SIPLErrorDetails *const, SIPLErrorDetails *const,
                                SIPLModuleErrorReadFlag const) override {
    return NVSIPL_STATUS_ERROR;
  }
  SIPLStatus DisableLink(uint32_t const) override { return NVSIPL_STATUS_ERROR; }
  SIPLStatus EnableLink(uint32_t const, bool const) override { return NVSIPL_STATUS_ERROR; }
  SIPLStatus ToggleLED(uint32_t const, bool) override { return NVSIPL_STATUS_ERROR; }
  SIPLStatus FillNvSciSyncAttrList(uint32_t const, INvSIPLClient::ConsumerDesc::OutputType const,
                                   NvSciSyncAttrList const, NvSiplNvSciSyncClientType const,
                                   uint32_t const) override {
    return NVSIPL_STATUS_ERROR;
  }
  SIPLStatus RegisterNvSciSyncObj(uint32_t const, INvSIPLClient::ConsumerDesc::OutputType const,
                                  NvSiplNvSciSyncObjType const, NvSciSyncObj const,
                                  uint32_t const) override {
    return NVSIPL_STATUS_ERROR;
  }
  SIPLStatus GetPipelineInterfaceProvider(uint32_t const, IInterfaceProvider *&interfaceProvider,
                                          uint32_t const) noexcept override {
    interfaceProvider = &provider;
    return NVSIPL_STATUS_OK;
  }
  SIPLStatus GetDeserializerInterfaceProvider(uint32_t const, IInterfaceProvider *&) override {
    return NVSIPL_STATUS_ERROR;
  }
  SIPLStatus GetModuleInterfaceProvider(uint32_t const, IInterfaceProvider *&) override {
    return NVSIPL_STATUS_ERROR;
  }
};

}  // namespace nvsipl
#endif
