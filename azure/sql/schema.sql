-- One-time database setup. Run as the Entra SQL admin (the SQL_ADMIN_LOGIN user) after the first deploy:
--   sqlcmd -S <sqlServerFqdn> -d telemetry --authentication-method ActiveDirectoryDefault -i azure/sql/schema.sql -v FUNCTION_APP_NAME=<functionAppName>
-- Safe to re-run.

IF OBJECT_ID(N'dbo.Telemetry', N'U') IS NULL
BEGIN
    CREATE TABLE dbo.Telemetry
    (
        Id                  UNIQUEIDENTIFIER NOT NULL CONSTRAINT PK_Telemetry PRIMARY KEY NONCLUSTERED,
        DeviceId            NVARCHAR(128)    NOT NULL,
        Source              NVARCHAR(32)     NOT NULL,  -- 'hab' or 'ground'
        MessageTimestampUtc DATETIME2(3)     NULL,      -- timestamp from the HAB/ground station
        EnqueuedTimeUtc     DATETIME2(3)     NOT NULL,  -- time IoT Hub received the message
        Latitude            FLOAT            NULL,
        Longitude           FLOAT            NULL,
        AltitudeM           FLOAT            NULL,
        TemperatureC        FLOAT            NULL,
        PressureHpa         FLOAT            NULL,
        Rssi                INT              NULL,
        Snr                 FLOAT            NULL,
        RawPayload          NVARCHAR(MAX)    NULL
    );

    CREATE CLUSTERED INDEX IX_Telemetry_Source_EnqueuedTime ON dbo.Telemetry (Source, EnqueuedTimeUtc);
END;
GO

-- Grants the Function App's managed identity access (requires running as an Entra user).
IF NOT EXISTS (SELECT 1 FROM sys.database_principals WHERE name = N'$(FUNCTION_APP_NAME)')
    CREATE USER [$(FUNCTION_APP_NAME)] FROM EXTERNAL PROVIDER;
GO

ALTER ROLE db_datareader ADD MEMBER [$(FUNCTION_APP_NAME)];
ALTER ROLE db_datawriter ADD MEMBER [$(FUNCTION_APP_NAME)];
GO
