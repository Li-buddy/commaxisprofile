#include "helper/result_helper.h"
#include "profiles/canopen/drive/canopen_scaling_strategy_drive.h"
#include "profiles/scaling/unit_defs.h"
#include "profiles/sercos/drive/sercos_scaling_strategy_drive.h"
#include "profiles/sercos/sercos_defs.h"
#include "test_scaling.h"
#include "profiles/data_sharing/sharing_handler.h"
#include <limits>

// Mockups
#include "mockup/external_bundles/ethercat_master/mock_ethercat_master_nodes.h"
#include "mockup/external_bundles/mock_datalayer_client.h"
#include "mockup/mock_fieldbus_adapter_coe.h"
#include "mockup/mock_fieldbus_adapter_soe.h"
#include "mockup/mock_profile_trace.h"
#include "mockup/mock_axisprofile_mapping_handler.h"

using namespace comm::axisprofile;

REGISTER_TEST(TestScaling);
REGISTER_TEST_TO_GROUP(TestScaling, 1_AutoTest);
REGISTER_TEST_TO_GROUP(TestScaling, 2_UnitTest);
REGISTER_TEST_TO_GROUP(TestScaling, Profiles_Scaling);


///////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////
//
// Constructor/Destructor
TestScaling::TestScaling() : m_testDataSet
{
  {PosScalingType::ROTARY, VelScalingType::ROTARY, AccScalingType::ROTARY, true,  true, true,   AxisProfileResult::STS_OK,   L"ALL rotary"},
  {PosScalingType::LINEAR, VelScalingType::LINEAR, AccScalingType::LINEAR, false, false, false, AxisProfileResult::STS_OK,   L"Linear, imperial unit"},
  {PosScalingType::ROTARY, VelScalingType::LINEAR, AccScalingType::ROTARY, true,  true,  true,   AxisProfileResult::ERR_NOK, L"Conflict Scaling"},
  {PosScalingType::LINEAR, VelScalingType::LINEAR, AccScalingType::LINEAR, false, true,  false,  AxisProfileResult::ERR_NOK, L"Conflict metric"},
}
{}


TestScaling::~TestScaling(void)
{}


///////////////////////////////////////////////////////////////////////////////////////////////////
///////////////////////////////////////////////////////////////////////////////////////////////////
//
// Test

HRESULT TestScaling::doInit()
{
  return S_OK;
}

HRESULT TestScaling::doTest()
{
  HRESULT hResult = S_OK;

  log(L"\n\n----------------------------------------------------------------");
  log(L"\n  Test the Scaling class");
  log(L"\n----------------------------------------------------------------\n");

  hResult |= testcheckScalingUniform();
  hResult |= testGetDeviceType();
  hResult |= testLinearTorqueScaling();
  hResult |= testModuloMethods();
  hResult |= testOutOfRangeHandling();

  ProfileBasicInfo profileBasicInfo;
  canopen::ScalingStrategyCoEDrive scaling{profileBasicInfo};
  scaling.setOutOfRangeErrLimit(2U);

  const auto checkClamp = [&](auto toRaw, ScalingDataCategory category, const ClampState& state) -> HRESULT
  {
    const auto convert = [&](double value) { return (scaling.*toRaw)(value); };
    using Raw = decltype(convert(0.0));
    constexpr Raw minimum = std::numeric_limits<Raw>::min();
    constexpr Raw maximum = std::numeric_limits<Raw>::max();
    const auto count = [&]() { return scaling.getOutOfRangeErrCnt(category); };

    if (convert(minimum) != minimum || count() != 0U || convert(maximum) != maximum || count() != 0U)
    {
      error(L"Exact limits must not count as a clamp (category %u).", static_cast<unsigned>(category));
      return E_FAIL;
    }
    for (unsigned burst = 0; burst < 2; ++burst)
    {
      if (convert(static_cast<double>(minimum) - 1.0) != minimum || count() != 1U || state.reported ||
          convert(static_cast<double>(maximum) + 1.0) != maximum || count() != 0U || !state.reported)
      {
        error(L"Unexpected saturation or threshold state (category %u).", static_cast<unsigned>(category));
        return E_FAIL;
      }
      if (convert(std::numeric_limits<double>::quiet_NaN()) != 0 || count() != 1U ||
          convert(std::numeric_limits<double>::infinity()) != maximum || count() != 0U || !state.reported ||
          convert(-std::numeric_limits<double>::infinity()) != minimum || count() != 1U)
      {
        error(L"Unexpected conversion or counter for non-finite input (category %u).", static_cast<unsigned>(category));
        return E_FAIL;
      }
      if (convert(-3.75) != -3 || count() != 0U || state.reported)
      {
        error(L"An in-range sample must truncate and reset the clamp state (category %u).", static_cast<unsigned>(category));
        return E_FAIL;
      }
    }
    return S_OK;
  };
  hResult |= checkClamp(&Scaling::convertPositionScaledToRaw, ScalingDataCategory::SCALINGDATA_POSITION, scaling.m_positionClamp);
  hResult |= checkClamp(&Scaling::convertVelocityScaledToRaw, ScalingDataCategory::SCALINGDATA_VELOCITY, scaling.m_velocityClamp);
  hResult |= checkClamp(&Scaling::convertTorqueScaledToRaw, ScalingDataCategory::SCALINGDATA_TORQUE, scaling.m_torqueClamp);

  scaling.m_posScalingLSBWeight = 2.0;
  scaling.m_posScalingLSBWeight_inv = 0.5;
  scaling.m_velScalingLSBWeight = 4.0;
  scaling.m_velScalingLSBWeight_inv = 0.25;
  scaling.m_torqueScalingLSBWeight = 0.5;
  scaling.m_torqueScalingLSBWeight_inv = 2.0;
  if (scaling.convertPositionRawToScaled(3) != 6.0 || scaling.convertPositionScaledToRaw(6.0) != 3 ||
      scaling.convertVelocityRawToScaled(3) != 12.0 || scaling.convertVelocityScaledToRaw(12.0) != 3 ||
      scaling.convertTorqueRawToScaled(3) != 1.5 || scaling.convertTorqueScaledToRaw(1.5) != 3)
  {
    error(L"Conversion did not use the configured weight for its category.");
    hResult = E_FAIL;
  }

  log(L"\n");
  return hResult;
}

HRESULT TestScaling::doEnd()
{
  return S_OK;
}

HRESULT TestScaling::testcheckScalingUniform()
{
  HRESULT hResult = S_OK;;
  log(L"\n<b>Test of check scaling uniformity.</b>");
  test::MockFieldbusAdapterCoE mockFieldbusAdapter{};
  test::MockDatalayerClient mockClient{};
  mockFieldbusAdapter.setDatalayer(static_cast<comm::datalayer::IClient*>(&mockClient));

  ProfileBasicInfo profileBasicInfo;
  profileBasicInfo.m_fieldbusAdapter = &mockFieldbusAdapter;

  // add assign item
  test::MockAxisProfileTrace profileTraceMockup {};
  test::MockAxisProfileMappingHandler mappingHandlerMockup {};
  //mock for position
  auto& assign = mappingHandlerMockup.getProfileAssignedInfo();
  assign.m_input.m_position = true;
  assign.m_input.m_velocity = true;
  assign.m_input.m_torqueForce = true;
  mappingHandlerMockup.setReturnValue(assign);

  canopen::ScalingStrategyCoEDrive testingScaling {profileBasicInfo};
  AxisProfileSharingHandler sharingHandler(&profileTraceMockup);
  sharingHandler.registSharingITF(SharingInterfaceType::ITF_TYPE_SCALING, &testingScaling);
  sharingHandler.registSharingITF(SharingInterfaceType::ITF_TYPE_MAPHANDLER, &mappingHandlerMockup);
    
  testingScaling.calcScalingLSBWeights();
  for(const auto& testCase : m_testDataSet)
  {
    hResult |= executeCheckScalingUniform(&testingScaling, testCase);
  }
  return hResult;
}

HRESULT TestScaling::executeCheckScalingUniform(comm::axisprofile::Scaling* testingScaling, const TestData& testCase)
{
  HRESULT hResult = S_OK;;
  testingScaling->m_positionType     = testCase.m_positionType;
  testingScaling->m_velocityType     = testCase.m_velocityType;
  testingScaling->m_accelerationType = testCase.m_accelerationType;
  testingScaling->m_posMetrication   = testCase.m_posMetrication;
  testingScaling->m_velMetrication   = testCase.m_velMetrication;
  testingScaling->m_accMetrication   = testCase.m_accMetrication;

  AxisProfileResult result = testingScaling->checkScalingUniform();
  if(result != testCase.m_expResult)
  {
    error(L"\n\t %ls test fails! Actual: %d, Expected: %d", testCase.m_testName, result, testCase.m_expResult);
    hResult = E_FAIL;
  }
  else
  {
    log(L"\n\t %ls test... <DARK_GREEN>OK</DARK_GREEN>", testCase.m_testName );
  }
  return hResult;
}

HRESULT TestScaling::testGetDeviceType()
{
  const std::vector<TestDataDeviceType> testDataSet =
  {
   // PositionScalingType         VelocityScalingType        TorqueScalingType              AccelerationScalingType    expected position scaling type              expected velocity scaling type            expected torque scaling type              expected acceleration scaling type        test name
    { PosScalingType::ROTARY,     VelScalingType::ROTARY,    TorqueScalingType::ROTARY,     AccScalingType::ROTARY,    AxisProfileDeviceScalingType::ROTATIONAL,   AxisProfileDeviceScalingType::ROTATIONAL, AxisProfileDeviceScalingType::ROTATIONAL, AxisProfileDeviceScalingType::ROTATIONAL, L"Rotational Scaling"},
    { PosScalingType::LINEAR,     VelScalingType::LINEAR,    TorqueScalingType::LINEAR,     AccScalingType::LINEAR,    AxisProfileDeviceScalingType::LINEAR,       AxisProfileDeviceScalingType::LINEAR,     AxisProfileDeviceScalingType::LINEAR,     AxisProfileDeviceScalingType::LINEAR,     L"Linear Scaling"},
    { PosScalingType::LINEAR,     VelScalingType::LINEAR,    TorqueScalingType::PERCENTAGE, AccScalingType::LINEAR,    AxisProfileDeviceScalingType::LINEAR,       AxisProfileDeviceScalingType::LINEAR,     AxisProfileDeviceScalingType::PERCENTAGE, AxisProfileDeviceScalingType::LINEAR,     L"torque percentage Scaling"},
    { PosScalingType::UNDEFINED,  VelScalingType::UNDEFINED, TorqueScalingType::UNDEFINED,  AccScalingType::UNDEFINED, AxisProfileDeviceScalingType::UNDEFINED,    AxisProfileDeviceScalingType::UNDEFINED,  AxisProfileDeviceScalingType::UNDEFINED,  AxisProfileDeviceScalingType::UNDEFINED,  L"Undefined Scaling"},
  };


  HRESULT hResult = S_OK;;
  log(L"\n<b>Test of device scaling type.</b>");
  test::MockFieldbusAdapterCoE mockFieldbusAdapter{};
  test::MockDatalayerClient mockClient{};
  mockFieldbusAdapter.setDatalayer(static_cast<comm::datalayer::IClient*>(&mockClient));
  ProfileBasicInfo profileBasicInfo;
  profileBasicInfo.m_fieldbusAdapter = &mockFieldbusAdapter;

  canopen::ScalingStrategyCoEDrive testingScaling{profileBasicInfo};
  for (const auto& testCase : testDataSet)
  {
    hResult |= executeGetDeviceType(&testingScaling, testCase);
  }

  // check torque and undefined
  if (testingScaling.getDeviceScalingType(AxisProfileDeviceValueType::UNDEFINED) != AxisProfileDeviceScalingType::UNDEFINED)
  {
    error(L"Scaling type of undefined is not undefined like expected");
  }

  testingScaling.getTorqueType(); // only for code coverage
  return hResult;
}

HRESULT TestScaling::executeGetDeviceType(comm::axisprofile::Scaling* testingScaling, const TestDataDeviceType& testCase)
{
  HRESULT hResult = S_OK;

  log(L"\n\t Running testcase %ls", testCase.m_testName);
  testingScaling->m_positionType     = testCase.m_positionType;
  testingScaling->m_velocityType     = testCase.m_velocityType;
  testingScaling->m_torqueType       = testCase.m_torqueType;
  testingScaling->m_accelerationType = testCase.m_accelerationType;
  // check torque and undefined
  if (testingScaling->getDeviceScalingType(AxisProfileDeviceValueType::POSITION) != testCase.m_expDeviceTypePos)
  {
    error(L"Scaling type of position is not as expected.");
  }

  // check velocity and undefined
  if (testingScaling->getDeviceScalingType(AxisProfileDeviceValueType::VELOCITY) != testCase.m_expDeviceTypeVel)
  {
    error(L"Scaling type of velocity is not as expected.");
  }

  // check torque and undefined
  if (testingScaling->getDeviceScalingType(AxisProfileDeviceValueType::TORQUE_FORCE) != testCase.m_expDeviceTypeTorque)
  {
    error(L"Scaling type of torque is not as expected.");
  }

  // check acceleration and undefined
  if (testingScaling->getDeviceScalingType(AxisProfileDeviceValueType::ACCELERATION) != testCase.m_expDeviceTypeAcc)
  {
    error(L"Scaling type of acceleration is not as expected.");
  }  

  return hResult;
}

HRESULT TestScaling::testLinearTorqueScaling()
{
  struct TestCase
  {
    std::uint16_t m_scalingType;               ///< S-0-0086 or 0x2906:01, bit 6 selects the load reference
    std::uint16_t m_factor;                    ///< Torque/force scaling factor, exponent -2
    AxisProfileDeviceScalingType m_expType;    ///< Expected torque/force data type
    double m_expFeedback;                      ///< Scaled feedback for 100 counts
    std::int16_t m_expCommand;                 ///< Raw command for -5 N or -5 Nm
    double m_expReference;                     ///< 100% in the same SI unit as the feedback
    const wchar_t* m_testName;
  };

  // A 1.5 Nm motor, 2:1 gear and 10 mm pitch give a rated load force of 600 * PI N.
  // Run the motor torque case first to check that switching back to force clears its Nm reference.
  constexpr std::uint32_t motorRatingRaw = 1500;
  constexpr double motorTorque = 1.5;
  constexpr double loadForce = 600.0 * PI;
  constexpr TestCase testCases[] =
  {
    {0x0002,  1, AxisProfileDeviceScalingType::ROTATIONAL,   1.0,     -500, motorTorque, L"Motor shaft torque in Nm"},
    {0x0041, 10, AxisProfileDeviceScalingType::LINEAR,      10.0,      -50, loadForce,   L"Load force in N"},
    {0x0001, 10, AxisProfileDeviceScalingType::LINEAR,      10.0,      -50, loadForce,   L"Motor shaft force in N"},
    // Percentage uses 0.1% per count. A -5 N command truncates to -2 counts.
    {0x0040,  1, AxisProfileDeviceScalingType::PERCENTAGE,  60.0 * PI,  -2, loadForce,   L"Load percentage"},
    {0x0000,  1, AxisProfileDeviceScalingType::PERCENTAGE,  60.0 * PI,  -2, loadForce,   L"Motor shaft percentage"}
  };

  const auto checkCases = [&](ScalingStrategy& scaling, const auto& writeScaling) -> HRESULT
  {
    test::MockAxisProfileTrace trace{};
    test::MockAxisProfileMappingHandler mapping{};
    auto& assign = mapping.getProfileAssignedInfo();
    assign.m_input.m_position = true;
    assign.m_input.m_velocity = true;
    assign.m_input.m_torqueForce = true;
    assign.m_output.m_torqueForce = true;
    mapping.setReturnValue(assign);

    AxisProfileSharingHandler sharingHandler(&trace);
    sharingHandler.registSharingITF(SharingInterfaceType::ITF_TYPE_SCALING, &scaling);
    sharingHandler.registSharingITF(SharingInterfaceType::ITF_TYPE_MAPHANDLER, &mapping);
    scaling.loadBootingTasks();

    for (const auto& testCase : testCases)
    {
      log(L"\n\t%ls", testCase.m_testName);
      const HRESULT writeResult = writeScaling(testCase.m_scalingType, testCase.m_factor, motorRatingRaw);
      RETURN_TEST_FAILED(writeResult, L"Setting torque scaling failed.");
      const auto result = scaling.calcScalingLSBWeights();
      RETURN_TEST_RESULT(result, testCase.m_testName, AxisProfileResult::STS_OK);
      RETURN_TEST_RESULT(scaling.getDeviceScalingType(AxisProfileDeviceValueType::POSITION),
                         L"Expected a linear axis.", AxisProfileDeviceScalingType::LINEAR);
      RETURN_TEST_RESULT(scaling.getDeviceScalingType(AxisProfileDeviceValueType::TORQUE_FORCE),
                         L"Unexpected torque/force data type.", testCase.m_expType);
      LOG_TEST_RESULT_FLT(scaling.getRateTorqueForce(), L"Rated load force must stay in N.", loadForce, 1e-9);
      const double reference = scaling.getTorqueForcePercentageReference();
      LOG_TEST_RESULT_FLT(reference, L"Incorrect 100% reference.", testCase.m_expReference, 1e-9);
      const double feedback = scaling.convertTorqueRawToScaled(100);
      LOG_TEST_RESULT_FLT(feedback, L"Incorrect torque/force feedback.", testCase.m_expFeedback, 1e-9);
      const auto command = scaling.convertTorqueScaledToRaw(-5.0);
      RETURN_TEST_RESULT(command, L"Incorrect torque/force command.", testCase.m_expCommand);

      if (testCase.m_expType == AxisProfileDeviceScalingType::ROTATIONAL)
      {
        // At 0.01 Nm/count, 0.75 Nm is 75 counts and 50% of the motor rating.
        const auto halfTorqueRaw = scaling.convertTorqueScaledToRaw(0.75);
        RETURN_TEST_RESULT(halfTorqueRaw, L"Motor torque must stay in Nm.", 75);
        const double halfFeedback = scaling.convertTorqueRawToScaled(halfTorqueRaw);
        LOG_TEST_RESULT_FLT(halfFeedback, L"Incorrect motor torque feedback.", 0.75, 1e-9);
        LOG_TEST_RESULT_FLT(halfFeedback, L"Expected 50% of rated motor torque.", 0.5 * reference, 1e-9);
      }
    }

    // Load-referenced torque is invalid on a linear axis.
    HRESULT writeResult = writeScaling(0x0042, 1, motorRatingRaw);
    RETURN_TEST_FAILED(writeResult, L"Setting load torque failed.");
    auto result = scaling.calcScalingLSBWeights();
    RETURN_TEST_RESULT(result, L"Load torque must be rejected.", AxisProfileResult::ERR_INVALID_ARGUMENT);
    LOG_TEST_RESULT_FLT(scaling.getTorqueForcePercentageReference(), L"Rejected scaling must clear the reference.", 0.0, 1e-9);

    // A zero rating cannot be used to calculate a percentage.
    writeResult = writeScaling(0x0002, 1, 0);
    RETURN_TEST_FAILED(writeResult, L"Setting zero motor rating failed.");
    result = scaling.calcScalingLSBWeights();
    RETURN_TEST_RESULT(result, L"Zero motor rating must be rejected.", AxisProfileResult::ERR_INVALID_ARGUMENT);
    LOG_TEST_RESULT_FLT(scaling.getTorqueForcePercentageReference(), L"Invalid motor rating must clear the reference.", 0.0, 1e-9);
    return S_OK;
  };

  log(L"\n<b>Linear axis torque scaling via SoE.</b>");
  test::MockEthercatMasterParamRequestNodeSoE soeNode{};
  test::MockDatalayerClient soeClient{};
  soeClient.m_testNode = &soeNode;
  test::MockFieldbusAdapterSoE soeAdapter{};
  soeAdapter.setDatalayer(&soeClient);
  ProfileBasicInfo soeInfo{};
  soeInfo.m_fieldbusAdapter = &soeAdapter;
  sercos::ScalingStrategySoEDrive soeScaling{soeInfo};
  auto& soe = soeNode.m_fbsHelper;
  constexpr std::uint16_t linearLoad = 0x0041;
  HRESULT hResult = soe.writeParam(sercos::S_0_0076_SCALING_POS_TYPE, linearLoad);
  hResult |= soe.writeParam(sercos::S_0_0044_SCALING_VEL_TYPE, linearLoad);
  hResult |= soe.writeParam(sercos::S_0_0160_SCALING_ACC_TYPE, linearLoad);
  hResult |= soe.writeParam(sercos::S_0_0078_SCALING_POS_EXPONENT, std::int16_t{-6});
  hResult |= soe.writeParam(sercos::S_0_0094_SCALING_TORQUE_EXPONENT, std::int16_t{-2});
  hResult |= soe.writeParam(sercos::S_0_0121_GEAR_INPUT_REVOLUTION, std::uint32_t{2});
  hResult |= soe.writeParam(sercos::S_0_0122_GEAR_OUTPUT_REVOLUTION, std::uint32_t{1});
  hResult |= soe.writeParam(sercos::S_0_0123_FEED_CONSTANT, std::uint32_t{10000});
  RETURN_TEST_FAILED(hResult, L"Setting linear SoE scaling failed.");
  const HRESULT soeResult = checkCases(soeScaling, [&](std::uint16_t type, std::uint16_t factor, std::uint32_t rating)
  {
    HRESULT result = soe.writeParam(sercos::S_0_0086_SCALING_TORQUE_TYPE, type);
    result |= soe.writeParam(sercos::S_0_0093_SCALING_TORQUE_FACTOR, factor);
    result |= soe.writeParam(sercos::S_0_0533_NOMINAL_TORQUE, rating);
    return result;
  });

  log(L"\n<b>Linear axis torque scaling via CoE.</b>");
  test::MockEthercatMasterSDORequestNodeCoE coeNode{};
  test::MockDatalayerClient coeClient{};
  coeClient.m_testNode = &coeNode;
  test::MockFieldbusAdapterCoE coeAdapter{};
  coeAdapter.setDatalayer(&coeClient);
  ProfileBasicInfo coeInfo{};
  coeInfo.m_fieldbusAdapter = &coeAdapter;
  canopen::ScalingStrategyCoEDrive coeScaling{coeInfo};
  auto& coe = coeNode.m_fbsHelper;
  // The default CoE units are linear with a position resolution of 1 micrometre.
  hResult = coe.writeParam(0x2906, 3, std::uint16_t{0xFFFE}); // Exponent -2
  hResult |= coe.writeParam(0x6091, 1, std::uint32_t{2});
  hResult |= coe.writeParam(0x6091, 2, std::uint32_t{1});
  hResult |= coe.writeParam(0x6092, 1, std::uint32_t{10000});
  RETURN_TEST_FAILED(hResult, L"Setting linear CoE scaling failed.");
  const HRESULT coeResult = checkCases(coeScaling, [&](std::uint16_t type, std::uint16_t factor, std::uint32_t rating)
  {
    HRESULT result = coe.writeParam(0x2906, 1, type);
    result |= coe.writeParam(0x2906, 2, factor);
    result |= coe.writeParam(0x6076, 0, rating);
    return result;
  });
  return soeResult | coeResult;
}

HRESULT TestScaling::testModuloMethods() const
{
  log(L"\n\n<b>Test modulo related functions.</b>");
  double moduloVlue {123.321};
  std::string errTxt {};

  ProfileBasicInfo profileBasicInfo;
  canopen::ScalingStrategyCoEDrive testingScaling {profileBasicInfo};
  auto scaling = static_cast<Scaling*>(&testingScaling);  //for code coverage

  log(L"\n\tSet and check to new modulo value...");
  auto retValue = scaling->checkAndSetModulo(moduloVlue, errTxt);
  LOG_TEST_RESULT(retValue, L"\nUnexpected return value!", AxisProfileResult::STS_OK);
  log(L"\n\tErrTxt: %ls", UTF8TOWIDE(errTxt));

  log(L"\n\tGet and check to modulo value...");
  auto actModValue = scaling->getModValue();
  LOG_TEST_RESULT_FLT(actModValue, L"Incorrect modulo value!", moduloVlue, STD_EPS);

  return S_OK;
}

HRESULT TestScaling::testOutOfRangeHandling()
{
  HRESULT hResult = S_OK;

  log(L"\n\n<b>Test out-of-range handling of "
      L"scaled-to-raw conversion.</b>");

  ProfileBasicInfo profileBasicInfo;
  canopen::ScalingStrategyCoEDrive scaling {profileBasicInfo};

  // Use identical scaled and raw values for this test.
  scaling.m_posScalingLSBWeight_inv = 1.0;
  scaling.m_velScalingLSBWeight_inv = 1.0;
  scaling.m_torqueScalingLSBWeight_inv = 1.0;

  // Check the default configuration.
  if (scaling.getOutOfRangeErrLimit() != 1U)
  {
    error(L"\n\tUnexpected default out-of-range error limit.");
    hResult = E_FAIL;
  }

  const auto checkOutOfRange = [&](auto toRaw, ScalingDataCategory category, const ClampState& state, const wchar_t* valueName) -> HRESULT
    {
      HRESULT result = S_OK;

      const auto convert = [&] (double value)
        {
          return (scaling.*toRaw)(value);
        };

      using Raw = decltype(convert(0.0));
      constexpr Raw MIN_VAL = std::numeric_limits<Raw>::min();
      constexpr Raw MAX_VAL = std::numeric_limits<Raw>::max();
      const double positiveOutOfRange = static_cast<double>(MAX_VAL) + 1.0;
      const double negativeOutOfRange = static_cast<double>(MIN_VAL) - 1.0;

      const auto count = [&] ()
        {
          return scaling.getOutOfRangeErrCnt(category);
        };

      constexpr std::uint32_t testLimits[] = {1U, 2U, 10U};

      for (const auto limit : testLimits)
      {
        log(L"\n\tTest %ls with out-of-range limit %u.",
            valueName, static_cast<unsigned>(limit));

        scaling.setOutOfRangeErrLimit(limit);

        LOG_TEST_RESULT(scaling.getOutOfRangeErrLimit(),
                        L"Unexpected out-of-range error limit!",
                        limit);

        // Reset state using a valid conversion.
        convert(0.0);

        // -------------------------------------------------------
        // Test 1: Normal conversion and exact boundaries.
        // -------------------------------------------------------

        if (convert(123.75) != 123 ||
            convert(MIN_VAL) != MIN_VAL ||
            convert(MAX_VAL) != MAX_VAL ||
            count() != 0U ||
            state.reported)
        {
          error(L"\n\tNormal conversion or boundary check failed.");
          result = E_FAIL;
        }

        // -------------------------------------------------------
        // Test 2: Continuous out-of-range conversions.
        // -------------------------------------------------------

        for (std::uint32_t i = 1U; i <= limit; ++i)
        {
          const auto rawValue = convert(positiveOutOfRange);
          const std::uint32_t expectedCount = (i == limit) ? 0U : i;
          const bool expectedReported = (i == limit);
          if (rawValue != MAX_VAL || count() != expectedCount || state.reported != expectedReported)
          {
            error(L"\n\t%ls clamping failed at occurrence %u. "
                  L"Counter: %u, expected: %u. "
                  L"Reported: %d, expected: %d.",
                  valueName,
                  static_cast<unsigned>(i),
                  static_cast<unsigned>(count()),
                  static_cast<unsigned>(expectedCount),
                  static_cast<int>(state.reported),
                  static_cast<int>(expectedReported));

            result = E_FAIL;
          }
        }

        // -------------------------------------------------------
        // Test 3: Continue clamping after diagnosis threshold.
        // -------------------------------------------------------

        for (std::uint32_t i = 0U; i < limit; ++i)
        {
          if (convert(negativeOutOfRange) != MIN_VAL || !state.reported)
          {
            error(L"\n\tUnexpected state after reporting.");
            result = E_FAIL;
          }
        }

        // -------------------------------------------------------
        // Test 4: Normal conversion resets the clamp state.
        // -------------------------------------------------------

        if (convert(0.0) != 0 || count() != 0U || state.reported)
        {
          error(L"\n\tClamp state was not reset.");
          result = E_FAIL;
        }

        // -------------------------------------------------------
        // Test 5: Interrupt the consecutive error sequence.
        // -------------------------------------------------------

        for (std::uint32_t i = 1U; i < limit; ++i)
        {
          convert(positiveOutOfRange);
        }

        if (count() != limit - 1U || state.reported)
        {
          error(L"\n\tUnexpected state before threshold.");
          result = E_FAIL;
        }

        // Interrupt the error sequence.
        convert(0.0);

        if (count() != 0U || state.reported)
        {
          error(L"\n\tInterrupted clamp sequence was not reset.");
          result = E_FAIL;
        }

        // -------------------------------------------------------
        // Test 6: A new sequence can trigger diagnosis again.
        // -------------------------------------------------------

        for (std::uint32_t i = 1U; i <= limit; ++i)
        {
          const auto rawValue = convert(negativeOutOfRange);
          const std::uint32_t expectedCount = (i == limit) ? 0U : i;
          if (rawValue != MIN_VAL ||
              count() != expectedCount ||
              state.reported != (i == limit))
          {
            error(L"\n\tNew clamping sequence failed.");
            result = E_FAIL;
          }
        }

        // Restore the initial state for the next test case.
        convert(0.0);
      }

      if (result == S_OK)
      {
        log(L"\n\t%ls out-of-range handling test... "
            L"<DARK_GREEN>OK</DARK_GREEN>", valueName);
      }

      return result;
    };

  hResult |= checkOutOfRange(&Scaling::convertPositionScaledToRaw, ScalingDataCategory::SCALINGDATA_POSITION,
                             scaling.m_positionClamp, L"Position");

  hResult |= checkOutOfRange(&Scaling::convertVelocityScaledToRaw, ScalingDataCategory::SCALINGDATA_VELOCITY,
                             scaling.m_velocityClamp, L"Velocity");

  hResult |= checkOutOfRange(&Scaling::convertTorqueScaledToRaw, ScalingDataCategory::SCALINGDATA_TORQUE,
                             scaling.m_torqueClamp, L"Torque");
  return hResult;
}

