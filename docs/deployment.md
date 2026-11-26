# Host the live API on Render

The API runs on a Mac or Windows for local use and on a free Render web service when you want the display to work with the computer off. All three run the same Python server and serve the same JSON and icon endpoints. Firebase Hosting's Spark plan serves static assets. Running a live backend through Firebase Functions, Firebase App Hosting or Cloud Run requires a billing account. [Firebase hosting options](https://firebase.google.com/docs/app-hosting/product-comparison) · [Render Free limits](https://render.com/docs/free)

## Deploy from the private GitHub repo

1. In [Render](https://dashboard.render.com/blueprints), select **New → Blueprint** and connect GitHub. When GitHub asks which repositories Render can access, select **Only select repositories** and choose `alexstrugacz/flight-matrix-project`.
2. Choose that repo and branch `main`, leave the Blueprint path at `render.yaml`, and deploy. The Blueprint creates one **Free** web service. Its health check is `/healthz`, which stays healthy while the flight feed warms up or is temporarily unavailable. [Render Blueprint setup](https://render.com/docs/infrastructure-as-code)
3. Copy the HTTPS service origin from the Render dashboard and run these checks, substituting that origin.

   ```sh
   base=https://YOUR-SERVICE.onrender.com
   curl -fsS "$base/healthz"
   curl -fsS "$base/api/current-flight"
   curl -fsS "$base/api/airline-icons/UAL.rgb565" | wc -c
   ```

   Expect `{"status":"ok"}`, a card with `"source": "adsb.lol"` or `"status": "no_flight"`, and exactly **1,152 bytes** for the icon. A free service can take about a minute to wake after 15 minutes with no requests. An HTTP 503 on the flight endpoint during warmup is retryable. [Render cold starts](https://render.com/docs/free#spinning-down-on-idle)

4. Set `flightApiUrl` in your ignored `firmware/flight_matrix/secrets.h` to `https://YOUR-SERVICE.onrender.com/api/current-flight` and upload again. The controller syncs its clock over the internet to validate the HTTPS certificate and polls the hosted endpoint every 30 seconds. Its local HTTP poll interval is 5 seconds.

## Configure the region

In the Render service's **Environment** page, set `FLIGHT_LAT`, `FLIGHT_LON`, and `FLIGHT_RADIUS_NM` to move the search center. The defaults are `41.9786`, `-87.9048`, and `75` for the Chicago O'Hare area. The HTTPS API publishes the selected flight card. Use a public airport as the center if you prefer to keep your precise location out of the service settings.

If you have an adsb.lol key, set `ADSB_LOL_API_KEY` on the same page. Anonymous quota is shared per outbound IP, so a cloud service may hit provider limits sooner than a local server. The API refreshes once per five minutes under normal operation, independent of how often the display polls. Stop the local **live** server when the hosted one takes over to avoid duplicating the upstream requests. [adsb.lol API keys and quota](https://www.adsb.lol/docs/open-data/api)

To enable matched routes, add `AIRLABS_API_KEY` in the service’s **Environment** settings. Choose a plan that returns the live identifiers and timestamps required by the [route matching checks](../README.md#live-routes).

The Blueprint installs Pillow for the weather radar. The firmware uses `/api/flight-map` and `/api/radar` on the same HTTPS service as the cards and forecasts.

To switch back, put the local `http://LAN_IP:8000/api/current-flight` URL in `secrets.h` and upload again.
